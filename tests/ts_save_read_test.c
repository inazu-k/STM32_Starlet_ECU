#include "ts_save_fixture.h"

static void identify_read(Fixture *f, uint32_t id, TsSaveRead *read, uint8_t *received)
{
    assert(query_id(f, id));
    assert(ts_save_read_begin(read, &f->store, &f->reader, received, PAGE));
}

/* 応答の到着ごとに受信範囲を登録する。 */
static bool accept_range(TsSaveRead *read, TsReadTag tag, unsigned first, unsigned end)
{
    for (unsigned i = first; i < end; i += 13) {
        unsigned n = end-i < 13 ? end-i : 13;
        if (!ts_save_read_accept(read, tag, i, n)) return false;
    }
    return true;
}

static TsSaveCheck fresh(Bench *b, uint32_t id, const uint8_t *expected)
{
    TsSaveRead read;
    uint8_t received[PAGE];
    identify_read(&b->f, id, &read, received);
    TsReadTag tag = read.tag;
    read_range(&b->f, id, received, 0, PAGE);
    assert(accept_range(&read, tag, 0, PAGE));
    return ts_save_read_finish(&read, &b->media, context(id), expected, PAGE);
}

/* 別の読出しバッファを使い、分割読出しの合間に停止中の変更を保存する。 */
static void update(Bench *b, uint32_t id, unsigned changes)
{
    Fixture *f = &b->f;
    TsReadout previous = f->reader;
    uint8_t scratch[PAGE], expected[PAGE];
    assert(ts_readout_init(&f->reader, previous.profile, scratch, PAGE));
    float data[WORDS];
    memcpy(data, active(f), PAGE);
    float original = data[7];
    for (unsigned i = 0; i < changes; ++i) {
        data[7] = i ? original : 88;
        encode_page(data, previous.profile->little_endian, expected);
        request(b, id, data, expected);
        assert(!b->burn.reuse);
        steps(b, id, STEPS);
        assert(!memcmp(active(f), data, PAGE));
    }
    f->reader = previous;
}

/* 比較用に、同じ時点の複製を使って受信履歴を渡さない全ページ照合を行う。 */
static TsSaveCheck page_only(Bench *b, uint32_t id, const uint8_t *received,
                             const uint8_t *expected)
{
    TsReadout copy = b->f.reader;
    uint8_t page[PAGE];
    memcpy(page, copy.page, PAGE);
    copy.page = page;
    copy.serial = 0; /* 受信追跡を開始しなかった場合の比較用 */
    return ts_storage_check_saved(&b->media, &b->f.store, &copy, context(id),
                                  received, expected, PAGE);
}

static void trial(bool csv, unsigned split, bool little, bool disconnect,
                  bool monitor, unsigned changes)
{
    Bench b;
    seed(&b);
    Fixture *f = &b.f;
    Records records = first_boot();
    uint32_t ref;
    TsReadProfile wire = profile;
    wire.little_endian = little;
    uint32_t id = restart(&b, &records, &ref, &wire, 2);
    TsSaveRead read;
    uint8_t received[PAGE], expected[PAGE], original[PAGE];
    encode_page(active(f), little, original);
    identify_read(f, id, &read, received);
    TsReadTag tag = read.tag;
    read_range(f, id, received, 0, split);
    assert(accept_range(&read, tag, 0, split));

    if (changes) update(&b, id, changes);
    if (monitor) assert(ecu_maps_restart_interlock(&f->store) == 2);
    if (disconnect) {
        /* 再識別後、先頭部分は応答したが届かず、受信側に旧接続の値が残る。 */
        uint8_t lost[PAGE];
        ts_readout_reset(&f->reader);
        identify_read(f, id, &read, received);
        assert(tag.serial != read.tag.serial);
        tag = read.tag;
        read_range(f, id, lost, 0, split);
    }
    read_range(f, id, received, split, PAGE);
    encode_page(active(f), little, expected);
    TsSaveCheck plain = page_only(&b, id, received, expected);
    bool same = !memcmp(received, expected, PAGE);
    assert(plain == ((disconnect ? same : !monitor && !changes) ? TS_SAVE_MATCH : TS_SAVE_UNKNOWN));

    assert(ts_storage_check_saved(&b.media, &f->store, &f->reader, context(id),
                                  received, expected, PAGE) == TS_SAVE_UNKNOWN);
    bool interrupted = disconnect || monitor || changes;
    bool accepted = accept_range(&read, tag, split, PAGE);
    if (split < PAGE) assert(accepted == !interrupted);
    TsSaveCheck result = ts_save_read_finish(&read, &b.media, context(id), expected, PAGE);
    assert(result == (interrupted ? TS_SAVE_UNKNOWN : TS_SAVE_MATCH));
    assert(!f->store.editing && !f->reader.identified);

    /* 完全な再読出しなら最新内容を確認できる。変更前の要求との比較も検査。 */
    assert(fresh(&b, id, expected) == TS_SAVE_MATCH);
    assert(fresh(&b, id, original) == (changes == 1 ? TS_SAVE_DIFFERENT : TS_SAVE_MATCH));
    if (csv) printf("%u,%u,%u,%u,%u,%u,%u,%u\n", split, (unsigned)little,
                    (unsigned)disconnect, (unsigned)monitor, changes, (unsigned)same,
                    plain == TS_SAVE_MATCH, result == TS_SAVE_MATCH);
}

static void delayed_replies(void)
{
    Bench b;
    seed(&b);
    Fixture *f = &b.f;
    Records records = first_boot();
    uint32_t ref;
    TsReadProfile wire = profile;
    uint32_t id = restart(&b, &records, &ref, &wire, 2);
    uint8_t received[PAGE], expected[PAGE];
    encode_page(active(f), false, expected);
    TsSaveRead prior, read;
    identify_read(f, id, &prior, received);
    TsReadTag old = prior.tag;
    read_range(f, id, received, 0, PAGE);
    assert(accept_range(&prior, old, 0, PAGE));
    identify_read(f, id, &read, received);
    assert(ts_save_read_finish(&prior, &b.media, context(id), expected, PAGE) == TS_SAVE_UNKNOWN);
    assert(f->reader.identified);
    read_range(f, id, received, 0, PAGE);
    assert(!ts_save_read_accept(&read, old, 0, 13));
    assert(ts_save_read_finish(&read, &b.media, context(id), expected, PAGE) == TS_SAVE_UNKNOWN);

    /* 読出し処理を作り直しても、同じ起動中に前の連番を再発行しない。 */
    assert(ts_readout_init(&f->reader, &wire, f->page, PAGE));
    identify_read(f, id, &read, received);
    assert(read.tag.serial > old.serial);
    read_range(f, id, received, 0, PAGE);
    assert(!ts_save_read_accept(&read, old, 0, 13));

    /* 同じ読出し連番でも別の起動の応答は拒否する。 */
    id = restart(&b, &records, &ref, &wire, 2);
    identify_read(f, id, &read, received);
    assert(old.serial == read.tag.serial && old.boot_id != read.tag.boot_id);
    read_range(f, id, received, 0, PAGE);
    assert(!ts_save_read_accept(&read, old, 0, 13));

    identify_read(f, id, &read, received);
    read_range(f, id, received, 0, PAGE);
    assert(ts_save_read_accept(&read, read.tag, 0, 13));
    assert(ts_save_read_accept(&read, read.tag, 0, 13) && read.received_until == 13);
    assert(accept_range(&read, read.tag, 10, PAGE));
    assert(ts_save_read_finish(&read, &b.media, context(id), expected, PAGE) == TS_SAVE_MATCH);
    assert(ts_save_read_finish(&read, &b.media, context(id), expected, PAGE) == TS_SAVE_UNKNOWN);
}

static void boundaries(void)
{
    Bench b;
    seed(&b);
    Fixture *f = &b.f;
    Records records = first_boot();
    uint32_t ref;
    TsReadProfile wire = profile;
    uint32_t id = restart(&b, &records, &ref, &wire, 2);
    uint8_t received[PAGE], expected[PAGE];
    encode_page(active(f), false, expected);
    TsSaveRead read;
    for (unsigned fault = 0; fault < 8; ++fault) {
        identify_read(f, id, &read, received);
        TsReadTag tag = read.tag;
        read_range(f, id, received, 0, 13);
        switch (fault) {
        case 0: assert(!ts_save_read_accept(&read, tag, 0, 0)); break;
        case 1: assert(!ts_save_read_accept(&read, tag, SIZE_MAX, 1)); break;
        case 2: assert(!ts_save_read_accept(&read, tag, 0, SIZE_MAX)); break;
        case 3: assert(!ts_save_read_accept(&read, tag, 0, 14)); break;
        case 4: received[12] ^= 1; assert(!ts_save_read_accept(&read, tag, 0, 13)); break;
        case 5: ts_readout_invalidate(&f->reader); break;
        case 6: ts_readout_reset(&f->reader); break;
        case 7:
            read_range(f, id, received, 13, PAGE);
            assert(accept_range(&read, tag, 0, PAGE));
            received[0] ^= 1;
            break;
        }
        assert(ts_save_read_finish(&read, &b.media, context(id), expected, PAGE) == TS_SAVE_UNKNOWN);
        assert(fresh(&b, id, expected) == TS_SAVE_MATCH);
    }
    assert(query_id(f, id));
    assert(!ts_save_read_begin(&read, &f->store, &f->reader, received, PAGE-1));
    assert(!ts_save_read_begin(&read, &f->store, &f->reader, f->page, PAGE));
    f->store.read_serial = UINT32_MAX-1;
    identify_read(f, id, &read, received);
    assert(read.tag.serial == UINT32_MAX && query_id(f, id));
    assert(!ts_save_read_begin(&read, &f->store, &f->reader, received, PAGE));
    assert(f->store.read_serial == UINT32_MAX);
    id = restart(&b, &records, &ref, &wire, 2);
    f->store.revision = UINT32_MAX-1;
    update(&b, id, 2);
    assert(f->store.revision == UINT32_MAX && query_id(f, id));
    assert(!ts_save_read_begin(&read, &f->store, &f->reader, received, PAGE));
    seed(&b);
    assert(power(f, NULL) == SYNC_BOOT_READ_ONLY);
    diagnostic(&b, 2);
    assert(query_id(f, 0));
    assert(!ts_save_read_begin(&read, &f->store, &f->reader, received, PAGE));
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("split,little_endian,disconnect,monitor_restart,changes,bytes_equal,page_match,tracked_match");
    for (unsigned split = 1; split <= PAGE; ++split)
        for (unsigned flags = 0; flags < 8; ++flags)
            for (unsigned changes = 0; changes <= 2; ++changes)
                trial(csv, split, flags & 1U, flags & 2U, flags & 4U, changes);
    delayed_replies();
    boundaries();
    if (!csv) puts("ts_save_read: all checks passed");
    return 0;
}
