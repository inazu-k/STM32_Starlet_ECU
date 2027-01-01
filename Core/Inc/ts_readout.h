#ifndef TS_READOUT_H
#define TS_READOUT_H

#include "ecu_maps.h"

/* EFI Analytics Basic Request Replyの読出し専用サブセット。
 * 固定部分（ページ識別子を含めてもよい）の後に %2o%2c を置く。
 * 信頼済みの定義を接続中は変更しない。実機用の既定値は持たない。 */
typedef struct {
    const uint8_t *query, *read_prefix;
    size_t query_size, prefix_size;
    const char *signature;
    EcuMapShape shapes[ECU_MAP_COUNT];
    uint16_t blocking_factor;
    bool little_endian;
} TsReadProfile;

/* main専用。初回読出し時に確定3表を専用バッファへ一括複製する。 */
typedef struct {
    const TsReadProfile *profile;
    uint8_t *page;
    size_t page_size;
    size_t read_until; /* 現在の複製から先頭より連続して応答したバイト数 */
    uint32_t boot_id; /* 識別時のECU起動番号 */
    uint32_t interlock_generation; /* 識別時の外部監視世代。通信には含めない。 */
    uint32_t serial;       /* 保存内容照合の受信追跡中だけ非ゼロ。通信には含めない。 */
    uint32_t map_revision; /* 識別時の確定RAMの変更回数 */
    bool identified, captured;
} TsReadout;

/* pageは設定RAM・送受信領域と重ならない専用領域。容量はバイト単位。
 * 本実装の対象は1ページ、F32、倍率1、オフセット0の定義のみ。 */
bool ts_readout_init(TsReadout *s, const TsReadProfile *profile,
                     uint8_t *page, size_t capacity);
/* 切断、タイムアウト、設定管理の再初期化時に呼び、再識別を必須にする。 */
void ts_readout_reset(TsReadout *s);
/* 識別状態を維持し、次の読出しで最新の表から複製し直す。 */
void ts_readout_invalidate(TsReadout *s);
/* 読戻し済みの全ページと現在の3表を、独立した期待値と照合する。
 * 照合のためページ領域を再利用し、読戻し状態を破棄する。 */
bool ts_readout_verify(TsReadout *s, const EcuTable2 *maps,
                       const uint8_t *expected, size_t size);
/* 完結した要求1件を渡す。戻り値は応答バイト数。0なら何も送信しない。
 * 識別は設定前も可能。再識別で以前のページを破棄する。
 * 受信の区切り、送信中の領域管理、運転状態による許可は呼出し側が担当。 */
size_t ts_readout_reply(TsReadout *s, const EcuMapStore *store,
                        const uint8_t *request, size_t length,
                        uint8_t *reply, size_t capacity);

/* 起動番号の照合を有効にしたホスト用。要求の発生時点の番号を渡す。 */
size_t ts_readout_reply_boot(TsReadout *s, const EcuMapStore *store, uint32_t boot_id,
                             const uint8_t *request, size_t length,
                             uint8_t *reply, size_t capacity);

/* 設定RAMと独立した読出し専用3表を使う場合。各配列の長さは呼出し元が保証する。
 * 接続中にデータ供給元を切り替えない。設定RAMには上のAPIを使う。 */
size_t ts_readout_reply_tables(TsReadout *s, const EcuTable2 *maps,
                               const uint8_t *request, size_t length,
                               uint8_t *reply, size_t capacity);

#endif
