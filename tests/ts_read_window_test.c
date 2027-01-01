#include "ts_save_fixture.h"

enum { TTL = 6, BLOCK = 32 };

typedef struct {
    Bench b;
    Records records;
    uint32_t id, ref;
    TsReadProfile wire;
    TsReadWindow window;
    uint8_t expected[PAGE], received[PAGE];
} Session;

typedef struct {
    TsRequestTag tag;
    unsigned offset, length;
    uint8_t bytes[BLOCK];
} Reply;

static void open_window(Session *s)
{
    Fixture *f = &s->b.f;
    assert(query_id(f, s->id));
    assert(ts_read_window_begin(&s->window, &s->b.media, &f->store, &f->reader,
                                s->received, s->expected, PAGE, TTL));
}

static void prepare_session(Session *s, bool little)
{
    seed(&s->b);
    s->records = first_boot();
    s->wire = profile;
    s->wire.little_endian = little;
    s->id = restart(&s->b, &s->records, &s->ref, &s->wire, 2);
    encode_page(active(&s->b.f), little, s->expected);
    /* 正しく配送された応答だけがこの初期値を書き換える。 */
    for (unsigned i = 0; i < PAGE; ++i) s->received[i] = s->expected[i] ^ 1U;
    open_window(s);
}

/* 要求は昇順に処理し、応答の配送だけを遅延・並べ替えする。 */
static Reply send_request(Session *s, unsigned offset, unsigned length, uint32_t now)
{
    Fixture *f = &s->b.f;
    Reply r = {.offset=offset, .length=length};
    r.tag = ts_read_window_issue(&s->window, offset, length, now);
    assert(r.tag.number && length <= BLOCK);
    uint8_t cmd[] = {'M','1',0,0,0,0};
    cmd[s->wire.little_endian ? 2 : 3] = (uint8_t)offset;
    cmd[s->wire.little_endian ? 4 : 5] = (uint8_t)length;
    assert(ts_readout_reply_boot(&f->reader, &f->store, s->id, cmd, sizeof cmd,
                                 r.bytes, sizeof r.bytes) == length);
    return r;
}

static void ignored(Session *s, Reply r, uint32_t now)
{
    uint8_t before[PAGE];
    memcpy(before, s->received, PAGE);
    size_t until = s->window.read.received_until;
    unsigned count = s->window.count;
    assert(ts_read_window_receive(&s->window, r.tag, r.bytes, r.length, now) == TS_REPLY_IGNORED);
    assert(!memcmp(before, s->received, PAGE));
    assert(until == s->window.read.received_until && count == s->window.count);
}

static void accept(Session *s, const Reply *r, uint32_t now)
{
    assert(ts_read_window_receive(&s->window, r->tag, r->bytes, r->length, now) ==
           TS_REPLY_ACCEPTED);
}

static void trial(bool csv, const unsigned order[4], unsigned retry, unsigned missing,
                  bool little, bool wrap, unsigned width)
{
    Session s;
    prepare_session(&s, little);
    uint32_t start_ms = wrap ? UINT32_MAX-3 : 100;
    Reply first[4], current[4];
    for (unsigned i = 0; i < 4; ++i) {
        unsigned n = i == 3 ? PAGE-3*width : width;
        current[i] = first[i] = send_request(&s, i*width, n, start_ms);
    }
    for (unsigned i = 0; i < 4; ++i) {
        if (retry & (1U << i)) {
            current[i] = send_request(&s, i*width, first[i].length, start_ms+1);
            assert(current[i].tag.number != first[i].tag.number);
        }
    }

    /* 欠落部分にだけ正しい値を残す。全バイトが一致しても受信は未完了。 */
    if (missing < 4) {
        const Reply *r = &current[missing];
        memcpy(s.received+r->offset, s.expected+r->offset, r->length);
    }
    unsigned accepted = 0, stale = 0, duplicates = 0, seen = 0;
    for (unsigned i = 0; i < 4; ++i) {
        unsigned j = order[i];
        uint32_t now = start_ms + 2 + i;
        if (retry & (1U << j)) {
            ignored(&s, first[j], now);
            ++stale;
        }
        if (missing != j) {
            accept(&s, &current[j], now);
            ++accepted;
            seen |= 1U << j;
            ignored(&s, current[j], now);
            ++duplicates;
        }
        if (retry & (1U << j)) {
            first[j].bytes[0] ^= 1U; /* 破損して遅れた旧応答も無視する。 */
            ignored(&s, first[j], now);
            ++stale;
        }
        unsigned prefix = 0;
        while (prefix < 4 && (seen & (1U << prefix))) ++prefix;
        assert(s.window.read.received_until == (prefix == 4 ? PAGE : prefix*width));
    }
    assert(!memcmp(s.received, s.expected, PAGE));
    TsSaveCheck result = ts_read_window_finish(&s.window, context(s.id));
    assert(result == (missing == 4 ? TS_SAVE_MATCH : TS_SAVE_UNKNOWN));
    assert(ts_read_window_finish(&s.window, context(s.id)) == TS_SAVE_UNKNOWN);
    assert(!s.b.f.reader.identified && !s.b.f.store.editing);
    if (csv) printf("%u%u%u%u,%u,%u,%u,%u,%d,%u,%u,%u,%u\n",
                    order[0], order[1], order[2], order[3], width, (unsigned)little,
                    (unsigned)wrap, retry, missing == 4 ? -1 : (int)missing,
                    accepted, stale, duplicates, result == TS_SAVE_MATCH);
}

static void matrix(bool csv)
{
    for (unsigned a = 0; a < 4; ++a)
        for (unsigned b = 0; b < 4; ++b) {
            if (a == b) continue;
            for (unsigned c = 0; c < 4; ++c) {
                if (a == c || b == c) continue;
                unsigned order[] = {a,b,c,6-a-b-c};
                for (unsigned retry = 0; retry < 16; ++retry)
                    for (unsigned missing = 0; missing <= 4; ++missing)
                        for (unsigned flags = 0; flags < 8; ++flags)
                            trial(csv, order, retry, missing, flags & 1U, flags & 2U,
                                  flags & 4U ? 27 : 32);
            }
        }
}

/* 先頭が遅れたまま4枠を使い切り、期限到達後に同じ範囲を再要求する。 */
static void deadlines(void)
{
    Session s;
    prepare_session(&s, false);
    uint32_t now = UINT32_MAX-2;
    for (unsigned block = 0; block < 3; ++block) {
        unsigned offset = block*36;
        Reply pending[4];
        for (unsigned i = 0; i < 4; ++i) pending[i] = send_request(&s, offset+9*i, 9, now);
        assert(!ts_read_window_issue(&s.window, offset+36, 9, now).number);
        for (unsigned i = 3; i; --i) accept(&s, &pending[i], now+TTL-1);
        assert(!ts_read_window_issue(&s.window, offset+9, 9, now+TTL-1).number);
        ignored(&s, pending[0], now+TTL);
        ignored(&s, pending[0], now+TTL+1);
        assert(!ts_read_window_issue(&s.window, offset, 8, now+TTL+1).number);
        Reply replacement = send_request(&s, offset, 9, now+TTL+1);
        ignored(&s, pending[0], now+TTL+2);
        accept(&s, &replacement, now+2*TTL);
        assert(!s.window.count && s.window.read.received_until == offset+36);
        now += 2*TTL;
    }
    assert(ts_read_window_finish(&s.window, context(s.id)) == TS_SAVE_MATCH);
}

static void boundaries(void)
{
    Session s;
    prepare_session(&s, true);
    TsReadWindow *w = &s.window;
    Fixture *f = &s.b.f;
    assert(!ts_read_window_issue(w, 1, 1, 0).number);
    assert(!ts_read_window_issue(w, 0, 0, 0).number);
    assert(!ts_read_window_issue(w, 0, 33, 0).number);
    assert(!ts_read_window_issue(w, SIZE_MAX, 1, 0).number);
    assert(!ts_read_window_issue(w, 0, SIZE_MAX, 0).number);
    Reply old = send_request(&s, 0, BLOCK, 0);
    assert(!ts_read_window_issue(w, 1, BLOCK, 0).number);
    assert(ts_read_window_finish(w, context(s.id)) == TS_SAVE_UNKNOWN);
    open_window(&s);
    Reply current = send_request(&s, 0, BLOCK, 0);
    assert(current.tag.number == old.tag.number && current.tag.read.serial != old.tag.read.serial);
    ignored(&s, old, 1);
    old.tag = current.tag;
    --old.tag.read.boot_id;
    ignored(&s, old, 1);
    accept(&s, &current, 1);
    assert(!ts_read_window_issue(w, 0, BLOCK, 1).number);
    w->last_number = UINT32_MAX-1;
    assert(ts_read_window_issue(w, BLOCK, BLOCK, 1).number == UINT32_MAX);
    assert(!ts_read_window_issue(w, BLOCK, BLOCK, 1).number);
    assert(ts_read_window_finish(w, context(s.id)) == TS_SAVE_UNKNOWN);
    assert(query_id(f, s.id));
    assert(!ts_read_window_begin(w, &s.b.media, &f->store, &f->reader, s.received, s.expected, PAGE, 0));
    assert(!ts_read_window_begin(w, &s.b.media, &f->store, &f->reader, s.received, s.expected, PAGE, UINT32_MAX));
    assert(!ts_read_window_begin(w, &s.b.media, &f->store, &f->reader, s.expected, s.expected, PAGE, TTL));
    assert(!ts_read_window_begin(w, &s.b.media, &f->store, &f->reader,
                                 (uint8_t *)s.b.slots[0], s.expected, PAGE, TTL));
    assert(power(f, NULL) == SYNC_BOOT_READ_ONLY);
    diagnostic(&s.b, 2);
}

static void invalidated(void)
{
    for (unsigned fault = 0; fault < 8; ++fault) {
        Session s;
        prepare_session(&s, false);
        Reply r = send_request(&s, 0, BLOCK, 10);
        uint32_t now = 11;
        const uint8_t *data = r.bytes;
        switch (fault) {
        case 0: --r.length; break;
        case 1: r.bytes[0] ^= 1; break;
        case 2: data = NULL; break;
        case 3: now = 9; break;
        case 4: ts_readout_reset(&s.b.f.reader); break;
        case 5: assert(ecu_maps_restart_interlock(&s.b.f.store) == 2); break;
        case 6: assert(query_id(&s.b.f, s.id)); break;
        case 7: {
            float changed[WORDS];
            memcpy(changed, active(&s.b.f), PAGE);
            changed[7] = 88;
            uint8_t expected[PAGE];
            encode_page(changed, false, expected);
            request(&s.b, s.id, changed, expected);
            steps(&s.b, s.id, STEPS);
            break;
        }
        }
        assert(ts_read_window_receive(&s.window, r.tag, data, r.length, now) == TS_REPLY_ABORTED);
        assert(ts_read_window_finish(&s.window, context(s.id)) == TS_SAVE_UNKNOWN);
        for (unsigned i = 0; i < PAGE; ++i) assert(s.received[i] == (s.expected[i] ^ 1U));
    }
}

int main(int argc, char **argv)
{
    bool csv = argc == 2 && !strcmp(argv[1], "--csv");
    if (csv) puts("order,width,little_endian,wrap,retry_mask,missing,accepted,stale_ignored,duplicates_ignored,confirmed");
    matrix(csv);
    deadlines();
    boundaries();
    invalidated();
    if (!csv) puts("ts_read_window: all checks passed");
    return 0;
}
