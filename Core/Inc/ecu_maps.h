#ifndef ECU_MAPS_H
#define ECU_MAPS_H

#include "ecu_model.h"
#include "engine_sync_service.h"

typedef struct { size_t nx, ny; } EcuMapShape;

/* 各操作時にmainが確認した条件。未確認の項目はfalseとする。
 * 操作間の条件失効時や同期サービス再初期化前にも必ず編集を中断する。 */
typedef struct {
    bool monitoring_ok;
    bool outputs_off;
    bool reservations_clear;
} EcuMapPermit;

/* 全条件を一度に観測する。再送で時刻と連番を更新しない。 */
typedef struct {
    EcuMapPermit permit;
    bool start_inhibited;
    uint32_t observed_tick, sequence;
} EcuInterlockSample;

/* ホスト評価用。NEとは独立した時計を同期サービスの排他内で読み取る。
 * nowは待ちや排他の再取得を行わない。上限は独立時計のtick単位。 */
typedef struct {
    uint32_t (*now)(void *context);
    void *context;
    uint32_t stall_ticks;
} EcuInterlockClock;

/* main専用。以下の内部状態と貸し出したRAMを呼出し側から変更しない。 */
typedef struct {
    EngineSyncService *sync;
    float *ram;
    size_t bank_size;
    size_t offset[ECU_MAP_COUNT + 1];
    EcuTable2 banks[2][ECU_MAP_COUNT];
    unsigned active, written;
    uint32_t revision; /* この起動中の確定RAMの変更回数。保存世代とは独立。 */
    uint32_t read_serial; /* 起動ごとに発行する保存内容照合用の連番 */
    uint32_t stop_id, capture_generation, rotation_epoch;
    bool configured, editing, diagnostic_only;
    /* 外部条件の報告と確定直前の照合は同期サービスの排他で保護する。 */
    struct {
        bool enabled, permit_ok, start_inhibited, lost, saving, service_mode;
        uint32_t valid_ticks;
        SyncSampleWindow window;
    } interlock;
    struct {
        EcuInterlockClock clock;
        uint32_t generation, ne_tick, reference_tick;
        bool clock_fault;
    } watch;
} EcuMapStore;

/* 初期化済み同期サービスと専用float配列を登録する。寸法は信頼済みの
 * 構成から与える。countは全RAMの要素数。成功しても初回確定まで有効表なし。 */
bool ecu_maps_init(EcuMapStore *store, EngineSyncService *sync,
                   const EcuMapShape shapes[ECU_MAP_COUNT], float *ram, size_t count);
/* ホスト評価用。操作時の許可に加え、外部条件の報告を必須にする。 */
bool ecu_maps_init_guarded(EcuMapStore *store, EngineSyncService *sync,
                           const EcuMapShape shapes[ECU_MAP_COUNT], float *ram, size_t count);
/* 時刻付き外部監視のホスト評価用。有効期間はNE時計の1～INT32_MAX tick。 */
bool ecu_maps_init_timed(EcuMapStore *store, EngineSyncService *sync,
                         const EcuMapShape shapes[ECU_MAP_COUNT], float *ram, size_t count,
                         uint32_t valid_ticks);
/* 報告元の再起動とNE時計停止を監視するホスト評価用。 */
bool ecu_maps_init_supervised(EcuMapStore *store, EngineSyncService *sync,
                              const EcuMapShape shapes[ECU_MAP_COUNT], float *ram, size_t count,
                              uint32_t valid_ticks, EcuInterlockClock clock);
/* 信頼したECU側から初回・再起動時に呼び、発行した世代を観測元に渡す。
 * 0は発行失敗。報告の内容から再起動を推測しない。 */
uint32_t ecu_maps_restart_interlock(EcuMapStore *store);
/* 識別時の世代を編集開始時と照合する。無効時は0。 */
uint32_t ecu_maps_interlock_generation(const EcuMapStore *store);
/* 観測時の世代を使用し、再送時や受信時には付け直さない。 */
bool ecu_maps_report_generation(EcuMapStore *store, uint32_t generation,
                                EcuInterlockSample sample);
/* 起動番号照合時は観測時の起動番号・監視世代の両方が必要。 */
bool ecu_maps_report_boot_generation(EcuMapStore *store, uint32_t boot_id, uint32_t generation,
                                     EcuInterlockSample sample);
/* 初回設定のホスト評価用。信頼したECU側の整備モードを同時に観測する。
 * PCからの指定は不可。通常の報告に戻すと整備モードは解除される。 */
bool ecu_maps_report_service(EcuMapStore *store, uint32_t boot_id, uint32_t generation,
                             EcuInterlockSample sample, bool service_mode);
/* 初期化後と各変化時に加え、期限前にも全条件を再観測する。
 * trueは報告の受理を示す。編集・保存許可は別途判定する。 */
bool ecu_maps_report_interlock_sample(EcuMapStore *store, EcuInterlockSample sample);
/* 待機中も有効期間および時計停止上限より短い間隔で呼ぶ。期限は延長しない。 */
void ecu_maps_poll_interlock(EcuMapStore *store);
/* 初期化後と条件の変化ごとに最新の全条件を通知する。未確認はfalse。
 * 同期サービスの排他外から呼ぶ。未通知の変化は検出できない。 */
void ecu_maps_report_interlock(EcuMapStore *store, EcuMapPermit permit, bool start_inhibited);
/* 保存モデル専用。保存開始時から始動防止の解除も失効対象にする。 */
bool ecu_maps_arm_save(EcuMapStore *store);
/* 停止とNE無入力を確認し、確定値があれば作業領域へ複製する。
 * 無入力の確認には同期サービスの定期実行が必要。独立監視が有効なら
 * 同じ停止期間内の有効な停止報告も必須。初回設定では整備モード、
 * 始動防止とNE未取得時専用の独立停止報告を操作ごとに照合する。 */
bool ecu_maps_begin(EcuMapStore *store, EcuMapPermit permit);
/* 復号済みの1表（X軸、Y軸、Y行X列のセルの順）を作業領域へコピーする。
 * countは実際のfloat要素数。通信上の形式は規定しない。失敗時は編集を破棄。 */
bool ecu_maps_stage(EcuMapStore *store, EcuMapPermit permit, EcuMapKind kind,
                    const float *data, size_t count);
/* 既存設定の部分編集。firstとcountは指定領域内のfloat要素単位。
 * セルは y * nx + x の順。範囲・表の基本条件に違反した場合は編集全体を破棄。 */
typedef enum { ECU_MAP_X, ECU_MAP_Y, ECU_MAP_CELLS } EcuMapPart;
bool ecu_maps_patch(EcuMapStore *store, EcuMapPermit permit, EcuMapKind kind,
                    EcuMapPart part, size_t first, const float *data, size_t count);
/* 確定表から開始した編集に限り、許可を再確認して作業中の全3表を返す。
 * 失効時は取消。返却先は次の操作までのみ参照可。 */
const EcuTable2 *ecu_maps_working(EcuMapStore *store, EcuMapPermit permit);
/* 全表の基本検証と停止再確認に成功した場合のみRAMを一括切替する。
 * Flashへの保存や実出力許可は行わない。失敗時は編集を破棄する。 */
bool ecu_maps_commit(EcuMapStore *store, EcuMapPermit permit);
/* 保存モデル専用。検証済み作業面の公開と完了印のRAM代入を同じ排他で行う。
 * markerは通常RAMのみ。物理Flash操作を排他内に持ち込まない。 */
bool ecu_maps_commit_marked(EcuMapStore *store, EcuMapPermit permit,
                            uint32_t *marker, uint32_t value);
/* 切断・失効・操作取消時に未確定の変更を破棄する。 */
void ecu_maps_abort(EcuMapStore *store);
/* 診断読出し専用の表も含む。制御計算や編集には渡さない。 */
const EcuTable2 *ecu_maps_readable(const EcuMapStore *store);
/* 確定済み3表を種類順に返す。未確定はNULL。次の確定後は再取得する。 */
const EcuTable2 *ecu_maps_active(const EcuMapStore *store);
/* 編集中の1表を読戻す。未設定はNULL。次の編集操作までのみ参照可。 */
const EcuTable2 *ecu_maps_preview(EcuMapStore *store, EcuMapPermit permit, EcuMapKind kind);

#endif
