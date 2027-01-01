#ifndef TS_BURN_H
#define TS_BURN_H

#include "ts_edit.h"

/* 電源断時に残る論理レコード。構造体の配置はFlashの記録形式ではない。 */
typedef struct {
    uint32_t version, generation, words;
    uint32_t nx[ECU_MAP_COUNT], ny[ECU_MAP_COUNT];
    uint32_t crc32, marker;
} TsRecord;

/* version、各配列のアドレス・容量は呼出し側の信頼済み設定。
 * 記録部と独立した2本のfloat配列を用意し、初回はrecordをゼロ初期化する。
 * 配列は設定RAM・通信バッファと共有しない。実Flashを直接渡さない。 */
typedef struct {
    uint32_t version;
    TsRecord record[2];
    float *values[2];
    size_t capacity[2];
} TsStorage;

/* 起動時、同期入力開始前の初期化済み・未設定のstoreにだけ復元する。
 * 成功時は世代番号、失敗時は0。復元は出力許可や停止確認を意味しない。 */
uint32_t ts_storage_restore(const TsStorage *storage, EcuMapStore *store);

/* 復元時に検出した状態。起動番号の発行可否とは独立して判定する。 */
typedef enum {
    TS_RESTORE_INVALID, TS_RESTORE_NO_VALID, TS_RESTORE_AMBIGUOUS,
    TS_RESTORE_VERIFY_FAILED, TS_RESTORE_NOT_QUIET, TS_RESTORE_OK
} TsRestoreStatus;

typedef struct {
    TsRestoreStatus status;
    uint32_t generation;  /* 復元できなければ0 */
    unsigned valid_slots; /* 検証を通った記録のビット集合。下位から領域0、1 */
} TsRestoreReport;

/* ts_storage_restoreの詳細版。初期化時にどちらか一方だけを呼ぶ。 */
TsRestoreReport ts_storage_restore_report(const TsStorage *storage, EcuMapStore *store);

/* 再接続時点の保存内容と、応答消失前の要求内容の照合結果。 */
typedef enum {
    TS_SAVE_UNKNOWN, TS_SAVE_DIFFERENT, TS_SAVE_MATCH
} TsSaveCheck;

/* ホスト専用。再識別後に受け取った全ページと、保存要求時の期待ページを
 * 同じ通信定義の独立したバッファで渡す。編集中は照合せず、その他は
 * 識別・読出し状態を消費する。結果は書込みや自動再送を許可しない。 */
TsSaveCheck ts_storage_check_saved(const TsStorage *storage, const EcuMapStore *store,
                                   TsReadout *reader, TsEditContext ctx,
                                   const uint8_t *received, const uint8_t *expected, size_t size);

/* 起動番号付きのホスト試験用。要求時の識別情報を応答の到着まで保持する。
 * 上位層で管理する情報であり、通信のバイト列には追加しない。 */
typedef struct { uint32_t boot_id, serial; } TsReadTag;

typedef struct {
    const EcuMapStore *store;
    TsReadout *reader;
    TsReadTag tag;
    const uint8_t *received;
    size_t received_until;
} TsSaveRead;

/* 再識別直後に開始。receivedは呼出し側の独立した全ページ受信領域。
 * 同じstoreでは直近の照合だけが有効。各応答を配置後に要求時のtagと
 * 範囲を渡す。失敗時は再識別からやり直す。起動中はstoreを再初期化しない。 */
bool ts_save_read_begin(TsSaveRead *read, EcuMapStore *store, TsReadout *reader,
                        const uint8_t *received, size_t size);
bool ts_save_read_accept(TsSaveRead *read, TsReadTag tag, size_t offset, size_t length);
TsSaveCheck ts_save_read_finish(TsSaveRead *read, const TsStorage *storage, TsEditContext ctx,
                                const uint8_t *expected, size_t size);

/* 複数の応答を待つホスト試験用。上位層が要求時の情報を保持し、
 * 応答到着時にそのまま渡す。通信手順や実機の同時要求数は未決。 */
enum { TS_READ_WINDOW_SIZE = 4 };
typedef struct { TsReadTag read; uint32_t number; } TsRequestTag;
typedef struct {
    size_t offset, length;
    uint32_t number, issued_ms;
    bool buffered;
} TsPendingRead;

typedef struct {
    TsSaveRead read;
    const TsStorage *storage;
    const uint8_t *expected;
    uint8_t *received;
    TsPendingRead pending[TS_READ_WINDOW_SIZE];
    unsigned count;
    uint32_t last_number, valid_ms, last_ms;
} TsReadWindow;

typedef enum {
    TS_REPLY_ABORTED, TS_REPLY_IGNORED, TS_REPLY_ACCEPTED
} TsReplyResult;

/* 識別後、先頭から連続した範囲を要求する。valid_msは1～INT32_MAX。
 * 発行失敗時は番号0。同じ未受信範囲の再要求は以前の番号を失効させる。 */
bool ts_read_window_begin(TsReadWindow *window, const TsStorage *storage, EcuMapStore *store,
                          TsReadout *reader, uint8_t *received, const uint8_t *expected,
                          size_t size, uint32_t valid_ms);
TsRequestTag ts_read_window_issue(TsReadWindow *window, size_t offset, size_t length,
                                  uint32_t now_ms);
/* 応答は独立バッファで渡す。旧番号・重複・期限切れは無視し、現要求の
 * 内容不一致や監視失効は中断する。完了確認は一度限り。 */
TsReplyResult ts_read_window_receive(TsReadWindow *window, TsRequestTag tag,
                                     const uint8_t *data, size_t length, uint32_t now_ms);
TsSaveCheck ts_read_window_finish(TsReadWindow *window, TsEditContext ctx);

typedef enum {
    TS_BURN_IDLE, TS_BURN_ERASE, TS_BURN_HEADER, TS_BURN_DATA,
    TS_BURN_CRC, TS_BURN_VERIFY, TS_BURN_FINISH
} TsBurnPhase;
typedef enum { TS_BURN_FAILED, TS_BURN_PENDING, TS_BURN_SAVED } TsBurnResult;

/* ゼロ初期化し、mainで直列に実行する。保存中は2レコードと編集状態を専有。 */
typedef struct {
    TsEdit edit;
    TsStorage *storage;
    TsRecord intended;
    TsBurnPhase phase;
    size_t copied;
    unsigned target;
    bool reuse;
} TsBurn;

/* 待機中に識別・全ページ読戻し済みの編集を引き取る。検証失敗時は編集を破棄。
 * 保存中の二重開始は進行中の処理を変更せずに拒否する。
 * 始動防止と入力監視を保証できない場合は許可しない。 */
bool ts_burn_begin(TsBurn *burn, TsStorage *storage, TsEdit *edit,
                   TsEditContext ctx, bool start_inhibited,
                   const uint8_t *expected, size_t size);
/* 1段階ずつ進める。データ段階は1回に1要素。毎回最新の条件を与える。 */
TsBurnResult ts_burn_step(TsBurn *burn, TsEditContext ctx, bool start_inhibited);
void ts_burn_cancel(TsBurn *burn);

#endif
