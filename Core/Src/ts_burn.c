#include "ts_burn.h"
#include <string.h>

#define COMPLETE UINT32_C(0x53415645)
_Static_assert(sizeof(float) == sizeof(uint32_t), "F32 required");

/* CRC-32/ISO-HDLC。各32ビット語を下位バイトから処理する。
 * ポインタ・構造体パディング・完了印を含めない。 */
static uint32_t crc_word(uint32_t crc, uint32_t word)
{
    crc ^= word;
    for (unsigned bit = 0; bit < 32; ++bit)
        crc = (crc >> 1) ^ ((crc & 1U) ? UINT32_C(0xedb88320) : 0U);
    return crc;
}

static uint32_t checksum(const TsRecord *r, const float *values)
{
    uint32_t crc = crc_word(UINT32_MAX, r->version);
    crc = crc_word(crc, r->generation);
    crc = crc_word(crc, r->words);
    for (unsigned i = 0; i < ECU_MAP_COUNT; ++i) {
        crc = crc_word(crc, r->nx[i]);
        crc = crc_word(crc, r->ny[i]);
    }
    for (size_t i = 0; i < r->words; ++i) {
        uint32_t bits;
        memcpy(&bits, values + i, sizeof bits);
        crc = crc_word(crc, bits);
    }
    return ~crc;
}

static bool overlaps_bytes(const void *a, size_t na, const void *b, size_t nb)
{
    uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    return x <= y ? y - x < na : x - y < nb;
}

static bool storage_ok(const TsStorage *st, const EcuMapStore *s)
{
    if (!st || !st->version || !s || !s->sync || !s->sync->initialized || !s->ram ||
        !s->bank_size || s->bank_size > UINT32_MAX ||
        s->bank_size > SIZE_MAX / sizeof(float) / 2) return false;
    size_t bytes = s->bank_size * sizeof(float);
    for (unsigned i = 0; i < 2; ++i) {
        if (!st->values[i] || st->capacity[i] < s->bank_size ||
            overlaps_bytes(st->values[i], bytes, s->ram, 2 * bytes)) return false;
    }
    return !overlaps_bytes(st->values[0], bytes, st->values[1], bytes);
}

/* 記録側の長さ・寸法を走査範囲やポインタ計算に使う前に信頼済み寸法と照合。 */
static bool valid(const TsStorage *st, const EcuMapStore *s, unsigned slot, uint32_t marker)
{
    const TsRecord *r = &st->record[slot];
    const float *data = st->values[slot];
    if (r->marker != marker || r->version != st->version || !r->generation ||
        r->words != s->bank_size) return false;
    for (unsigned i = 0; i < ECU_MAP_COUNT; ++i) {
        const EcuTable2 *t = &s->banks[0][i];
        if (r->nx[i] != t->nx || r->ny[i] != t->ny) return false;
    }
    if (r->crc32 != checksum(r, data)) return false;
    for (unsigned i = 0; i < ECU_MAP_COUNT; ++i) {
        size_t nx = r->nx[i], ny = r->ny[i];
        const float *x = data + s->offset[i];
        EcuTable2 t = {x, x + nx, x + nx + ny, nx, ny};
        if (!ecu_map_validate((EcuMapKind)i, t, nx, ny, nx * ny)) return false;
    }
    return true;
}

enum { NO_RECORD = -1, AMBIGUOUS = -2 };

static int latest(const TsStorage *st, const EcuMapStore *s, unsigned *valid_slots)
{
    bool a = valid(st, s, 0, COMPLETE), b = valid(st, s, 1, COMPLETE);
    if (valid_slots) *valid_slots = (a ? 1U : 0U) | (b ? 2U : 0U);
    if (!a) return b ? 1 : NO_RECORD;
    if (!b) return 0;
    if (st->record[0].generation == st->record[1].generation) return AMBIGUOUS;
    return st->record[1].generation > st->record[0].generation ? 1 : 0;
}

TsRestoreReport ts_storage_restore_report(const TsStorage *st, EcuMapStore *s)
{
    TsRestoreReport report = {.status = TS_RESTORE_INVALID};
    if (!storage_ok(st, s) || s->configured || s->editing) return report;
    int slot = latest(st, s, &report.valid_slots);
    if (slot < 0) {
        report.status = slot == AMBIGUOUS ? TS_RESTORE_AMBIGUOUS : TS_RESTORE_NO_VALID;
        return report;
    }
    memcpy(s->ram, st->values[slot], s->bank_size * sizeof(float));
    if (checksum(&st->record[slot], s->ram) != st->record[slot].crc32) {
        report.status = TS_RESTORE_VERIFY_FAILED;
        return report;
    }

    /* 起動直後のみ公開。NE未取得を停止扱いにせず、編集許可は与えない。 */
    EngineSyncService *sync = s->sync;
    SyncPlatform p = sync->platform;
    uint32_t key = p.enter(p.context);
    bool ok = !sync->count && !sync->high_water && !sync->dropped_events && !sync->loss_pending &&
              !sync->core.have_ne && !sync->stops && sync->core.fault == SYNC_OK;
    if (ok) {
        s->active = 0;
        s->configured = true;
        s->revision = 1;
    }
    p.leave(p.context, key);
    report.status = ok ? TS_RESTORE_OK : TS_RESTORE_NOT_QUIET;
    if (ok) report.generation = st->record[slot].generation;
    return report;
}

uint32_t ts_storage_restore(const TsStorage *st, EcuMapStore *s)
{
    return ts_storage_restore_report(st, s).generation;
}

/* 読出し用の複製、受信ページ、保存要求時の控えを互いに独立させる。 */
static bool separate_pages(const TsStorage *st, const EcuMapStore *s, const TsReadout *reader,
                           const uint8_t *received, const uint8_t *expected, size_t size)
{
    const uint8_t *pages[] = {reader->page, received, expected};
    for (unsigned i = 0; i < 3; ++i) {
        if (!pages[i] || overlaps_bytes(pages[i], size, s->ram, 2 * size) ||
            overlaps_bytes(pages[i], size, st->values[0], size) ||
            overlaps_bytes(pages[i], size, st->values[1], size)) return false;
        for (unsigned j = 0; j < i; ++j)
            if (overlaps_bytes(pages[i], size, pages[j], size)) return false;
    }
    return true;
}

/* 読出し中に別の設定を経て同じ値に戻った場合も、古い照合を続けない。 */
static bool current_read(const EcuMapStore *s, const TsReadout *reader)
{
    if (!reader || !reader->profile || !reader->identified || !ecu_maps_active(s) ||
        s->editing || reader->boot_id != s->sync->boot_id || s->revision == UINT32_MAX ||
        reader->map_revision != s->revision) return false;
    uint32_t generation = ecu_maps_interlock_generation(s);
    return (!s->watch.clock.now || generation) && reader->interlock_generation == generation;
}

TsSaveCheck ts_storage_check_saved(const TsStorage *st, const EcuMapStore *s,
                                   TsReadout *reader, TsEditContext ctx,
                                   const uint8_t *received, const uint8_t *expected, size_t size)
{
    /* 編集・保存中は専有状態に触れない。受信追跡中はfinishを経由する。 */
    if (!reader || reader->serial || (s && s->editing)) return TS_SAVE_UNKNOWN;
    TsSaveCheck result = TS_SAVE_UNKNOWN;
    const EcuTable2 *maps = ecu_maps_active(s);
    if (!current_read(s, reader) || !storage_ok(st, s) || !ctx.link_ok || !ctx.compatible ||
        reader->boot_id != ctx.boot_id ||
        size != reader->page_size || size != s->bank_size * sizeof(float) ||
        !separate_pages(st, s, reader, received, expected, size)) goto done;

    /* RAMだけ確定した変更や、古い読出し結果で保存成功と判定しない。 */
    int slot = latest(st, s, NULL);
    if (slot < 0 || memcmp(st->values[slot], s->ram + s->active * s->bank_size, size) ||
        !ts_readout_verify(reader, maps, received, size)) goto done;
    result = memcmp(received, expected, size) ? TS_SAVE_DIFFERENT : TS_SAVE_MATCH;
done:
    ts_readout_reset(reader);
    return result;
}

bool ts_save_read_begin(TsSaveRead *read, EcuMapStore *s, TsReadout *reader,
                        const uint8_t *received, size_t size)
{
    if (!read) return false;
    *read = (TsSaveRead){0};
    if (!received || !current_read(s, reader) || reader->captured || !reader->boot_id ||
        reader->serial || s->read_serial == UINT32_MAX || size != reader->page_size ||
        overlaps_bytes(received, size, reader->page, size) ||
        overlaps_bytes(received, size, s->ram, 2 * s->bank_size * sizeof(float))) return false;
    /* 通信側を再初期化しても、同じ起動中に古い連番を再発行しない。 */
    reader->serial = ++s->read_serial;
    *read = (TsSaveRead){s, reader, {reader->boot_id, reader->serial}, received, 0};
    return true;
}

static bool same_read(const TsSaveRead *read)
{
    return read && read->reader && read->store && read->tag.serial &&
           read->tag.serial == read->store->read_serial && read->tag.boot_id == read->reader->boot_id &&
           read->tag.serial == read->reader->serial;
}

/* 失効した照合で、後から始まった読出しを取り消さない。 */
static void discard_read(TsSaveRead *read)
{
    if (same_read(read) && !read->store->editing) ts_readout_reset(read->reader);
    if (read) *read = (TsSaveRead){0};
}

bool ts_save_read_accept(TsSaveRead *read, TsReadTag tag, size_t offset, size_t length)
{
    if (!same_read(read) || tag.boot_id != read->tag.boot_id || tag.serial != read->tag.serial ||
        !current_read(read->store, read->reader)) goto reject;
    const TsReadout *reader = read->reader;
    /* ECUの応答済み範囲と受信側の連続範囲を別々に確認。重複分は数えない。 */
    if (!reader->captured || !length || length > reader->profile->blocking_factor ||
        offset > read->received_until || offset > reader->read_until ||
        length > reader->read_until - offset ||
        memcmp(read->received + offset, reader->page + offset, length)) goto reject;
    if (offset + length > read->received_until) read->received_until = offset + length;
    return true;
reject:
    discard_read(read);
    return false;
}

TsSaveCheck ts_save_read_finish(TsSaveRead *read, const TsStorage *st, TsEditContext ctx,
                                const uint8_t *expected, size_t size)
{
    if (!same_read(read) || read->received_until != read->reader->page_size) {
        discard_read(read);
        return TS_SAVE_UNKNOWN;
    }
    read->reader->serial = 0;
    TsSaveCheck result = ts_storage_check_saved(st, read->store, read->reader, ctx,
                                               read->received, expected, size);
    *read = (TsSaveRead){0};
    return result;
}

bool ts_read_window_begin(TsReadWindow *w, const TsStorage *st, EcuMapStore *s,
                          TsReadout *reader, uint8_t *received, const uint8_t *expected,
                          size_t size, uint32_t valid_ms)
{
    if (!w) return false;
    *w = (TsReadWindow){0};
    if (!valid_ms || valid_ms > INT32_MAX || !reader || !storage_ok(st, s) ||
        size != s->bank_size * sizeof(float) || size != reader->page_size ||
        !separate_pages(st, s, reader, received, expected, size) ||
        !ts_save_read_begin(&w->read, s, reader, received, size)) return false;
    w->storage = st;
    w->received = received;
    w->expected = expected;
    w->valid_ms = valid_ms;
    return true;
}

/* 未着の要求だけを失効させる。既に検証済みの応答は先頭の到着を待つ。
 * 時刻は同一の時計から渡し、呼出し間隔は半周未満とする。 */
static bool window_current(TsReadWindow *w, uint32_t now)
{
    if (!w) return false;
    if (!same_read(&w->read) || !current_read(w->read.store, w->read.reader) ||
        (w->last_number && now - w->last_ms > INT32_MAX)) {
        discard_read(&w->read);
        return false;
    }
    w->last_ms = now;
    for (unsigned i = 0; i < w->count; ++i) {
        TsPendingRead *p = &w->pending[i];
        if (!p->buffered && now - p->issued_ms >= w->valid_ms) p->number = 0;
    }
    return true;
}

TsRequestTag ts_read_window_issue(TsReadWindow *w, size_t offset, size_t length, uint32_t now)
{
    if (!window_current(w, now) || w->last_number == UINT32_MAX || !length ||
        length > w->read.reader->profile->blocking_factor ||
        offset >= w->read.reader->page_size || length > w->read.reader->page_size - offset)
        return (TsRequestTag){0};

    size_t next = w->read.received_until;
    unsigned i = 0;
    for (; i < w->count; ++i) {
        const TsPendingRead *p = &w->pending[i];
        if (p->offset == offset && p->length == length && !p->buffered) break;
        next = p->offset + p->length;
    }
    if (i == w->count) {
        if (offset != next || i == TS_READ_WINDOW_SIZE) return (TsRequestTag){0};
        ++w->count;
    }
    w->pending[i] = (TsPendingRead){offset, length, ++w->last_number, now, false};
    return (TsRequestTag){w->read.tag, w->last_number};
}

TsReplyResult ts_read_window_receive(TsReadWindow *w, TsRequestTag tag,
                                     const uint8_t *data, size_t length, uint32_t now)
{
    if (!window_current(w, now)) return TS_REPLY_ABORTED;
    if (!tag.number || tag.read.boot_id != w->read.tag.boot_id ||
        tag.read.serial != w->read.tag.serial) return TS_REPLY_IGNORED;

    unsigned i = 0;
    while (i < w->count && w->pending[i].number != tag.number) ++i;
    if (i == w->count || w->pending[i].buffered) return TS_REPLY_IGNORED;

    /* 応答から書込み位置を推測せず、発行時に登録した範囲だけを使う。 */
    TsPendingRead *p = &w->pending[i];
    const TsReadout *reader = w->read.reader;
    if (!data || length != p->length || !reader->captured ||
        p->offset + length > reader->read_until ||
        memcmp(data, reader->page + p->offset, length)) {
        discard_read(&w->read);
        return TS_REPLY_ABORTED;
    }
    memmove(w->received + p->offset, data, length);
    p->buffered = true;
    while (w->count && w->pending[0].buffered) {
        if (!ts_save_read_accept(&w->read, w->read.tag, w->pending[0].offset, w->pending[0].length))
            return TS_REPLY_ABORTED;
        --w->count;
        memmove(w->pending, w->pending+1, w->count * sizeof *w->pending);
    }
    return TS_REPLY_ACCEPTED;
}

TsSaveCheck ts_read_window_finish(TsReadWindow *w, TsEditContext ctx)
{
    if (!w || !w->read.reader) return TS_SAVE_UNKNOWN;
    TsSaveCheck result = ts_save_read_finish(&w->read, w->storage, ctx, w->expected,
                                            w->read.reader->page_size);
    *w = (TsReadWindow){0};
    return result;
}

static const float *working_data(const EcuMapStore *s)
{
    return s->ram + (1U - s->active) * s->bank_size;
}

void ts_burn_cancel(TsBurn *b)
{
    if (!b) return;
    ts_edit_cancel(&b->edit);
    *b = (TsBurn){0};
}

bool ts_burn_begin(TsBurn *b, TsStorage *st, TsEdit *edit,
                   TsEditContext ctx, bool start_inhibited,
                   const uint8_t *expected, size_t size)
{
    if (!b || b->phase != TS_BURN_IDLE || !edit) return false;
    EcuMapStore *s = edit->store;
    if (!start_inhibited || !storage_ok(st, s) || !ecu_maps_arm_save(s) ||
        !ts_edit_poll(edit, ctx) ||
        !ts_readout_verify(edit->reader, ecu_maps_working(s, ctx.permit), expected, size))
        goto reject;

    int previous = latest(st, s, NULL);
    if (previous == AMBIGUOUS) goto reject;
    const float *data = working_data(s);
    bool same = previous >= 0 &&
                !memcmp(data, st->values[previous], s->bank_size * sizeof(float));
    uint32_t generation = previous >= 0 ? st->record[previous].generation : 0;
    if (!same && generation == UINT32_MAX) goto reject;

    /* 応答消失後の同一内容の再送では旧世代を消去しない。 */
    unsigned target = same ? (unsigned)previous : (previous == 0 ? 1U : 0U);
    TsRecord r = {.version = st->version, .generation = same ? generation : generation + 1,
                  .words = (uint32_t)s->bank_size};
    for (unsigned i = 0; i < ECU_MAP_COUNT; ++i) {
        r.nx[i] = (uint32_t)s->banks[0][i].nx;
        r.ny[i] = (uint32_t)s->banks[0][i].ny;
    }
    r.crc32 = checksum(&r, data);
    *b = (TsBurn){.storage = st, .edit = *edit, .intended = r, .target = target,
                  .phase = same ? TS_BURN_FINISH : TS_BURN_ERASE, .reuse = same};
    b->edit.last_ms = ctx.now_ms;
    *edit = (TsEdit){0};
    return true;

reject:
    ts_edit_cancel(edit);
    return false;
}

static bool matches(const TsBurn *b)
{
    const EcuMapStore *s = b->edit.store;
    const TsRecord *r = &b->storage->record[b->target];
    /* 保存開始後に反対側が同世代以上の有効な記録に変わった場合、
     * 確定しても再起動で対象を一意に選べないため、再送でも成功を返さない。 */
    unsigned other = 1U - b->target;
    if (b->storage->record[other].generation >= r->generation &&
        valid(b->storage, s, other, COMPLETE)) return false;
    return r->generation == b->intended.generation && r->version == b->intended.version &&
           r->crc32 == b->intended.crc32 &&
           valid(b->storage, s, b->target, b->reuse ? COMPLETE : 0) &&
           !memcmp(working_data(s), b->storage->values[b->target], s->bank_size * sizeof(float));
}

TsBurnResult ts_burn_step(TsBurn *b, TsEditContext ctx, bool start_inhibited)
{
    if (!b || b->phase == TS_BURN_IDLE) return TS_BURN_FAILED;
    if (!start_inhibited || !ts_edit_poll(&b->edit, ctx)) goto fail;

    EcuMapStore *s = b->edit.store;
    TsRecord *r = &b->storage->record[b->target];
    switch (b->phase) {
    case TS_BURN_ERASE:
        /* 論理消去。完了印を失効させ、残った旧データは順次上書きする。 */
        *r = (TsRecord){0};
        b->phase = TS_BURN_HEADER;
        break;
    case TS_BURN_HEADER:
        *r = b->intended;
        r->crc32 = 0;
        b->phase = TS_BURN_DATA;
        break;
    case TS_BURN_DATA:
        memcpy(b->storage->values[b->target] + b->copied,
               working_data(s) + b->copied, sizeof(float));
        if (++b->copied == s->bank_size) b->phase = TS_BURN_CRC;
        break;
    case TS_BURN_CRC:
        r->crc32 = b->intended.crc32;
        b->phase = TS_BURN_VERIFY;
        break;
    case TS_BURN_VERIFY:
        if (!matches(b)) goto fail;
        b->phase = TS_BURN_FINISH;
        break;
    case TS_BURN_FINISH:
        /* 検証後の変化も確認し、完了印とRAM面の切替を同一の排他で確定。 */
        if (!matches(b) || !ecu_maps_commit_marked(s, ctx.permit, &r->marker, COMPLETE))
            goto fail;
        ts_burn_cancel(b);
        return TS_BURN_SAVED;
    default:
        goto fail;
    }
    return TS_BURN_PENDING;
fail:
    ts_burn_cancel(b);
    return TS_BURN_FAILED;
}
