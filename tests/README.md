# 同期デコーダのホスト試験

ホスト用C11コンパイラを使い、ルートのARM用CMake設定と分離して実行する。

```powershell
cmake -S tests -B build/sync-host -G Ninja
cmake --build build/sync-host
ctest --test-dir build/sync-host --output-on-failure
```

コンパイラやNinjaがPATHにない場合は、インストール済みの実体を`CMAKE_C_COMPILER`と`CMAKE_MAKE_PROGRAM`で指定する。テストの周期範囲100〜2000 tick、停止3000 tickは模擬試験専用であり、実機用設定値ではない。

検証対象は全24歯からの取得開始、G2先着、同期確定までの待機、周期変動、Gの誤位置・誤種類・重複・欠落・不正入力、NEの短周期・欠落・時刻逆転、32 bit時刻周回、固定停止時間、ノイズによる停止時刻の非延長、停止後の再取得、キャプチャ欠落通知、設定値の検証。

入力のGはNE立下りに対応したレベル取得結果である。NE/Gの実際の取得遅延や電気波形の成立は、このホスト試験では検証しない。

`engine_sync_service`試験では64件のキュー境界、満杯時の非上書き、欠落通知中の結果無効化、世代更新後の再取得、イベント取出し中の割り込み相当の入力追加、継続入力中の処理件数制限、停止前後のイベントの一括処理、時刻周回、空確認の直前の入力到来、割り込みマスク復元を検証する。プラットフォーム関数を模擬して競合するタイミングに入力を挿入するもので、実CPUの割り込み遅延の測定ではない。



## NE/Gから論理噴射方式までの統合試験

`ctest --test-dir build/sync-host -R "^injection_sync$" --output-on-failure` で単独実行できる。
[injection_sync_test.c](injection_sync_test.c)では、模擬時計1 MHzで400 rpmと500 rpmの歯列を作り、初回歯から停止・再始動までを一括処理した場合と1件ずつ処理した場合で比較する。初回待機、同期成立、低回転復帰、要求時刻、仮想予約の取消と終了保持、停止時の破棄、異常ラッチ、キュー満杯・あふれ、取出し中の欠落、時刻周回を検証する。予約は試験側で作る。出力波形や実機の遅延は測定しない。

## NE/G・燃料計算から仮想タイマまでの統合試験

`ctest --test-dir build/sync-host -R "^injection_fuel$" --output-on-failure` で単独実行できる。
[injection_fuel_test.c](injection_fuel_test.c)では、1 MHzの模擬時計と確定済み3表を使用する。試験条件では400 rpmで増量後の半量とdead timeで5 ms、500 rpmの初回位相確定前は3 ms、確定後の全量は5 msとなる。A終了角45度とTDCオフセット15度を与え、A・Bの終了が12歯ずれ、各組が24歯ごとに繰り返すことを確認する。64歯の一括処理と個別処理を同じ期待時刻で照合する。さらにTDCオフセット24通りとA終了角720通りの計17,280組で、両組の開始・終了時刻を整数角から求めた期待値と照合する。

開始時刻超過・旧パルスとの重複・低回転復帰・停止と同時の開始・再始動、入力無効・未校正・同期喪失・キュー欠落、停止中の確定表切替も確認する。値はすべてホスト試験専用。

## 点火時期・ドウェル・仮想予約の統合試験

`ctest --test-dir build/sync-host -R "^ignition_plan$" --output-on-failure` で単独実行できる。
[ignition_plan_test.c](ignition_plan_test.c)では、模擬NE/Gと1 MHzの時計を使う。500 rpm、MAP 60 kPa、電池電圧12 Vの試験値では、補間結果は15度BTDC、3 msとなる。TDCオフセット0度で同期した場合、52 ms後に通電を開始し、55 ms後に点火、その後は60 ms間隔になる。値は実車の校正値に使用しない。

- 720通りのTDCオフセットで、開始が間に合わない場合の診断、または4回分の予定時刻とTDC位置を照合する。負のBTDC、時計の周回、64件一括処理と個別処理、500から625 rpmへの加速も確認する。
- 確定表と編集中の表、定数ドウェル、最大通電時間、最小非通電時間、高回転時の時間不足、無効入力と数値範囲を検証する。
- 停止と開始・点火が同時の場合、未開始と通電中で扱いを分ける。再始動歯、G位置異常、取得欠落で古い予約が再生されないことを確認する。

<a id="engine-simulation"></a>
## 噴射・点火の統合シミュレーション

冒頭のCMakeビルド後、[engine_simulation_test.c](engine_simulation_test.c)を単独で実行する。CSVは任意。Windowsでは実行ファイル名に `.exe` を付ける。

```sh
ctest --test-dir build/sync-host -R "^engine_simulation$" --output-on-failure
./build/sync-host/engine_simulation_tests --csv > build/sync-host/simulation.csv
```

各試験は1 MHzの共通時計と模擬3表を使用する。CSVの `elapsed_us` は各シナリオ開始からの経過時間。噴射の `index` はA＝0、B＝1。通電開始と点火は#1圧縮TDCから180度ごとの位置0～3を示す。`snapshot` はキュー処理後の状態で、歯をまとめて投入した区間は最後の状態のみ記録する。`ignition_stage` は停止や異常で凍結された場合、最後の論理状態を示す。実コイルの状態は表さない。

| シナリオ | 確認内容 |
|---|---|
| drive | 400→500→625→400→500 rpmから停止。個別処理と64件＋8件の一括処理で同じ28イベントを照合する |
| stop_pending | 280 msで停止期限と両開始が一致。噴射と通電を開始しない |
| stop_active | 279 msで噴射と通電を開始。280 msで噴射を終了し、点火側は通電中の記録と予定時刻を保持。再始動では点火を自動再開しない |
| lost_phase | 噴射・通電中にG位置異常を挿入。再同期だけでは通常要求を再開しない |

driveの466 msでは、先に予約したB組の開始が481 msに残っているため、次周期を予約できず `b_rejected_total` が1になる。478.5 msの低回転復帰で未開始分を取り消す。一定速予測と各組1件の未開始枠による制約を再現する試験であり、実機の角度精度や動的な再予約方式は未確定。

CSVの4例のほか、時計周回、同時刻の噴射終了と点火、空キューの繰返し、入力欠落・キューあふれ、設定の不一致、共通入力と空気質量の無効化を検証する。

<a id="engine-timing"></a>
## 加減速時の角度誤差の比較

[engine_timing_test.c](engine_timing_test.c)は、[共通の試験設定](engine_sim_fixture.h)で固定予約、直近1周期による更新、3周期中央値による更新を比較する。冒頭のCMakeビルド後に次を実行する。

```sh
ctest --test-dir build/sync-host -R "^engine_timing$" --output-on-failure
./build/sync-host/engine_timing_tests --csv > build/sync-host/angle-errors.csv
```

模擬NEの24番目（0始まり）で同期し、この時点を累積角0度とする。1歯30度で、前後のNE時刻からイベントの角度を線形補間する。次の歯は事後評価にだけ用いる。目標は噴射A終了168度・B終了528度から各720度ごと、点火は15度BTDCで165度から180度ごと。噴射幅5 msと通電幅3 msも照合する。

| profile | 模擬NE周期の条件 |
|---|---|
| steady | 10 ms一定 |
| drive | 従来の加減速試験。400→500→625→400→500 rpm |
| step_up / step_down | 31番目から10→8 ms、または8→10 ms |
| ramp_up / ramp_down | 同期後40歯にわたり1歯50 µsずつ10→8 ms、または8→10 ms |
| ripple | 8.8 msと9.2 msの交互入力 |
| reversal | 9 msを基本とし、28番目を8 ms、29番目を10 msとする |

driveは元の歯列の最終歯（累積1410度）までを評価する。全数同時方式の区間にある噴射終了888度と、最終歯より後の点火1425度は対象外。他の7条件は同期後1440度まで評価する。各方式で噴射終了31件、点火63件が対象。

CSVの `elapsed_us` は試験開始からの経過時間。`error_deg` は実行時の累積角から目標角を引いた値で、正は遅れ、負は早まりを示す。`missing` は評価対象の未実行を示し、時刻・角度・誤差を空欄にして集計から除く。新規予約拒否が発生した周期と未実行の周期が同じとは限らない。

| method | 噴射終了の最大絶対誤差 | 噴射未実行 | 点火の最大絶対誤差 | 点火未実行 |
|---|---:|---:|---:|---:|
| fixed | 177.00度 | 2 | 59.40度 | 0 |
| latest | 8.67度 | 0 | 8.33度 | 0 |
| median3 | 3.33度 | 0 | 0.68度 | 0 |

固定予約で未実行の2件はdriveのB組528度とstep_upのB組1248度。driveの528度は固定予約で低回転復帰時に取り消され、両更新方式で462.8 msに終了する。緩やかな加減速では直近1周期、変化の反転では固定予約が最も正確だった。試験値は実機の許容誤差や校正値を規定しない。

## 3表の設定管理

`ctest --test-dir build/sync-host -R "^ecu_maps$" --output-on-failure` で単独実行できる。
[ecu_maps_test.c](ecu_maps_test.c)は、実際の同期サービスに模擬時刻とNE/Gを与え、停止期間の識別、初回3表の必須化、編集値の分離、取消後の再編集、寸法と長さの異常、各表の不正値による全体拒否を確認する。確定直前にNE割り込みと取得欠落も個別に挿入する。試験用の表寸法・値は実車校正に使わない。

## CMakeを使わない実行と追加試験

```sh
python3 tests/run_host_tests.py
```

`CC`でホストCコンパイラを指定できる。すべてC11、警告をエラーとしてコンパイルする。
追加したecu_model試験は不等間隔の補間・独立軸クランプ・不正軸・非有限値、λ/VE/dead timeの独立参照、500rpm境界と燃料分配、TDC校正・停止時の無効化、12周期待機、方式切替、予定終了保持・重複／遅刻見送り・時刻周回・停止時の予約破棄を検証する。
sensor試験はHALをスタブ化し、4チャネルのハンドル・保存先の対応、設定／開始／変換待ち／停止の各失敗時の無効化、TPS未取得を水温で代用しないことを検証する。
実波形・実センサ・タイマIRQの精度は検証範囲に含まない。


`ecu_regression`は追加コードのレビューで判明した条件を再現する。初回位相未確定の500rpm以上→未満で待機をリセットすること、無効入力／位相喪失の追加確認状態を保持すること、燃料計算の有限入力による中間overflowと最終underflowの扱い、NULL設定時の結果消去、微小TDCオフセットで角度が720度にならないことを確認する。


`model_boundary`はテーブルの軸／格子数のバイト数overflowを配列走査より前に拒否することと、予定終了の遅刻通知、同じ呼出しに含まれる正常開始との共存、時刻周回時の終了遅刻を検証する。
検査付きの実行例（GCC、Linux）:

```sh
ASAN_OPTIONS=detect_leaks=0 CC='cc -O2 -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all' python3 tests/run_host_tests.py
```

`detect_leaks=0`はptrace下でLeakSanitizerが動作しない環境向け。AddressSanitizerの境界外アクセス検査と未定義動作の検査は有効のまま。これはリーク検査の実施を意味しない。

<a id="ts-readout"></a>

## TunerStudio用の識別・読出し（Q12）

`python3 tests/run_host_tests.py` でCの境界試験とPythonによる定義照合を含む全18件を実行する。CMakeの場合、Python 3が見つからないときは `ts_ini` と `ts_uart_ini` を除く16件になる。

```sh
bash tools/check.sh
ctest --test-dir build/check-host -R '^ts_(readout|edit|burn|ini|uart|uart_ini)$' --output-on-failure
```

- [ts_readout_test.c](ts_readout_test.c) は起動直後、編集時、誤ったページ、短い要求、容量不足、寸法不一致、2バイトの長さとオフセット、両バイト順、切断、再識別を確認する。分割中にRAMを2回切り替えて同じ面を再利用し、旧値を読み終えてから新値を取得できることも検証する。
- [ts_ini_test.py](ts_ini_test.py) は [ts_host.ini](ts_host.ini) の定義から要求を組み立て、ホスト試験実行ファイルの `--stdio` にバイナリで渡す。32バイトと7バイトの分割で同じ108バイトを読み、独立した各軸、単位、セル順、負の進角と端数を照合する。試験データを車両の校正値には使用しない。
- ホスト例では `49 44` に対し `Starlet HOST RO 1`、続く `4D 31 00 00 00 04` に対し `42 C8 00 00`（VEの先頭回転数100 rpm）が返る。実アプリでの.ini受理、シリアル接続、実時間動作は別途検証する。
- [ts_uart_test.c](ts_uart_test.c) はUSART2のレジスタと時刻を模擬し、分割・連続受信、送信中の入力、時刻周回、期限切れ、過負荷、エラー、再識別を確認する。`ts_uart_ini` は同じ.iniでこの割込み経路の応答も照合する。

### 停止中の編集・変更取消（ホスト）

[ts_edit_test.c](ts_edit_test.c) は実際の同期サービスとRAM管理に模擬NE入力を与え、確定済み3表を準備する。独立した軸、セルの部分更新、同値再送、元の値への復帰、明示取消と再編集を検証する。分割読戻しの欠落・重複、照合不一致、読戻し後の作業RAMの変化、期限切れ、通信異常、再識別、回転再開、切替直前の入力・欠落で旧設定が残ることも確認する。試験の期限は実機用設定ではない。

### 二重保存・電源断復旧（ホスト）

[ts_burn_test.c](ts_burn_test.c) は [編集試験と共通の模擬入力](ts_edit_fixture.h) で、保存対象の27要素と全軸を照合する。初回・更新・旧面再利用の3回について、各32ステップの直前と完了後に新しいRAMで復元する。完了前は旧世代（初回は未設定）、完了後は新世代だけが見えることを確認する。単独実行は `ctest --test-dir build/check-host -R '^ts_burn$' --output-on-failure`。

形式・寸法・CRC・完了印の破損、CRCが正しい不正λ、同世代と世代上限、両記録無効、再送、再起動後の再保存、始動防止の解除、通信断、確定直前のNEと取得欠落も試験する。実ボードのFlashにはアクセスしない。

### NUCLEOでの読出し確認（手動・未実施）

1. 負荷と車両配線を切り離したベンチで、[ビルド環境](../Docs_design/Codex_Cloud.md)の `bash tools/check.sh --firmware` が作る `build/check-arm-TS/stm32_starlet_ecu.elf` を対象にする。TS構成は通信のみ有効。試験コマンドはボードへの書込みを行わない。
2. USART2（PA2 TX、PA3 RX）とPCの接続・電圧・ジャンパを確認する。PC側のポートを他のアプリから解放し、対象のポート名に置き換える。pySerialはこの手動試験だけで使用する。

```sh
python -m pip install pyserial==3.5
python tests/ts_ini_test.py --port COM5
```

3. 115200 bps・8N1で識別後、108バイトの固定表を32バイトと7バイトに分けて2度読み、全軸・全セルを照合する。署名不一致や応答不足は失敗。切断・再接続後も同じ結果を確認する。通信エラー時は再識別からやり直す。
4. 次に対象版のTunerStudio MSで試験用.iniの読込みと通信記録を確認する。試験用署名は `Starlet HOST RO 1`。版、経路、要求列、応答長、再接続結果を記録する。試験用.iniの対応版は未確定。書込みやBurnは対象外。
