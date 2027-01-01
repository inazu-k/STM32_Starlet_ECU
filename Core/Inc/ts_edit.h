#ifndef TS_EDIT_H
#define TS_EDIT_H

#include "ts_readout.h"

/* 各操作とmainの監視周期で更新する。互換版の照合・転送の健全性は
 * 上位層が確認する。識別応答を送っただけでは更新を許可しない。 */
typedef struct {
    EcuMapPermit permit;
    uint32_t now_ms;
    bool link_ok, compatible;
    uint32_t boot_id; /* 要求発生時の起動番号。従来構成では0。 */
} TsEditContext;

/* ゼロ初期化してmainで直列に使う。開始から終了までstoreとreaderを専有する。
 * 切断・再識別・同期サービス再初期化の前に必ずcancelを呼ぶ。 */
typedef struct {
    EcuMapStore *store;
    TsReadout *reader;
    uint32_t last_ms, idle_ms;
} TsEdit;

bool ts_edit_begin(TsEdit *edit, EcuMapStore *store, TsReadout *reader,
                   TsEditContext ctx, uint32_t idle_ms);
/* 受信がない間も呼ぶ。監視だけでは有効期限を延長しない。 */
bool ts_edit_poll(TsEdit *edit, TsEditContext ctx);
/* 未確定の差分がある表のビット集合。各ビットは 1U << EcuMapKind。 */
unsigned ts_edit_changes(const TsEdit *edit);
/* 復号・転送検査済みの値。first/countは指定領域の要素単位。 */
bool ts_edit_write(TsEdit *edit, TsEditContext ctx, EcuMapKind kind,
                   EcuMapPart part, size_t first, const float *data, size_t count);
/* 既存のページ読出し要求で作業値を返す。再識別要求は編集を取り消す。 */
size_t ts_edit_read(TsEdit *edit, TsEditContext ctx, const uint8_t *request,
                    size_t length, uint8_t *reply, size_t capacity);
/* 最終変更後の読戻しと独立した期待ページ全体の一致を確認し、RAMのみ確定。
 * 成否を問わず編集を終了する。次回は再識別が必要。 */
bool ts_edit_apply(TsEdit *edit, TsEditContext ctx, const uint8_t *expected, size_t size);
void ts_edit_cancel(TsEdit *edit);

#endif
