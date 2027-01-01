# STM32 Starlet ECU

4E-FTEエンジン向けの制御ECUをSTM32上に開発するプロジェクトです。最終的には純正ECUを置き換え、センサ入力に基づく燃料噴射・点火制御を目指します。

## 開発ターゲット

- 試作ボード: ST NUCLEO-F446RE
- MCU: STM32F446RET6
- 言語: C11
- ビルドシステム: CMake、Ninja、GNU Arm Embedded Toolchain

ボードのコネクタとMCU端子の対応は[ピンマップ](hardware/pinmap.md)を参照してください。ECU機能の端子割当、要求、未確定事項は[ECU要求仕様書](Docs_design/ECU_Requirements_Specification.md)に記載しています。

![NUCLEO-F446RE ピンアサイン](Docs_design/NUCREO-F446RE_ピンアサイン.png)

![STM32F446RET6 構成図](Docs_design/STM32F446RET6_構成図.png)

## 現在の開発状況

**Codexクラウドでの作業**　開始ブランチは `develop`。リポジトリ直下で `python3 tests/run_host_tests.py` を実行すると、STM32 SDKなしでホスト試験を開始できます。[クラウド環境の準備と作業手順](Docs_design/Codex_Cloud.md)・[開発ガイド](AGENTS.md)を参照してください。

`STARLET_SYNC_BENCH=ON` では、NE/Gの取得結果から噴射方式を判定し、全数同時要求を記録します。停止・方式切替時は論理予約を整理します。実パルスは生成しません。通常ビルドはこの接続を無効にしています。

[要求番号を使わないタイムアウト後の再同期試験](tests/README.md#resync)では、再識別して2回読み直しても、両方に古い応答が届くと変更を見逃す例がありました。[仮想COM用の照合ツール](tests/README.md#win11-vcp)は固定3表の読出し専用です。保存成功の判定には使えません。

[複数要求の遅延・重複・順序逆転試験](tests/README.md#read-window)では、要求番号を保持できる条件で、欠落した応答を古いデータで補って保存確認してしまう例がないことをホストで検証しました。

[分割読出し中の複合障害試験](tests/README.md#save-read)では、再切断や監視元の再起動、設定変更が重なった場合に、古い受信データを保存確認に使わないことをホストで検証しました。

[保存応答消失後の再接続・再送試験](tests/README.md#save-retry)では、世代番号が同じでも内容が異なる設定を区別し、同一内容の再送で保存領域を消去・更新しないことをホストで確認しました。

[起動番号と保存マップの複合故障試験](tests/README.md#boot-maps)では、起動異常時に読み出せる設定、復旧後の編集・保存条件、旧世代に戻って再保存する途中の電源断をホストで確認しました。

[起動時の診断と復旧試験](tests/README.md#boot-diagnostics)では、起動番号を発行できなかった段階と原因を記録し、再起動で復旧する場合と、正しい記録を戻す必要がある場合を区別しました。ホスト評価専用です。

[起動番号の巻戻しと複数ビット破損の比較](tests/README.md#boot-checkpoint)では、独立カウンタを併用して、主記録と照合記録が同時に巻き戻った場合の番号再利用を防げる条件を調べました。ホスト評価専用です。

[起動番号の破損と連続電源断の試験](tests/README.md#boot-recovery)では、主記録と照合記録の整合性を確認し、起動番号を確定できない場合は検証済みの設定だけを診断用に読み出します。ホスト評価専用です。

[保存中の電源断とECU再起動の試験](tests/README.md#power-cycle)では、電源断前の報告や編集要求を起動番号で区別し、3表の復元と監視再確立後の再編集を確認します。ホスト評価専用です。

[外部監視の再起動と時計停止の試験](tests/README.md#interlock-restart)では、監視元の世代を切り替えて旧報告と旧編集を拒否し、独立時計でNE時計の停止を検出します。両時計が同時に停止すると検出できません。ホスト評価専用です。

[外部安全条件の更新期限の試験](tests/README.md#interlock-time)では、報告元の停止や古い許可の再送、RAM切替・模擬保存の確定直前の期限切れと、再識別後の復旧を確認します。ホスト評価専用です。

[停止誤報と外部安全条件の複合試験](tests/README.md#interlock)では、操作の合間や確定直前に通知された安全条件の喪失を記録し、RAM切替と模擬保存を中断できるか検証します。ホスト評価専用です。

[停止報告の遅延・再送・固着試験](tests/README.md#rotation-sample)では、観測時刻と連番、運転中の回転確認を編集条件に追加して比較します。NE断後に新しい停止誤報が続く場合は、実際の停止と区別できません。ホスト評価専用です。

[独立した回転監視のホスト試験](tests/README.md#rotation-monitor)では、NEが途絶えたときに別の入力で回転を検出し、RAM編集と模擬保存を拒否できるか確認します。監視異常・期限切れ・再始動と、誤った停止報告を受けた場合の限界も検証します。実ボードでは無効です。

[停止時の入力診断](tests/README.md#stop-diagnostics)では、停止期限までに周期異常で棄却したNEの有無や取得欠落を記録します。RAM編集のホスト試験では棄却した歯も含めて無入力時間を確認します。NEが届かない場合は回転中の信号途絶と物理停止を区別できません。

[低回転の欠歯・再始動と500 rpm境界](tests/README.md#engine-restart)では、250～1,000 rpmで欠歯後の停止通知、RAM編集の可否、噴射の再開と点火の保留を検証します。500 rpm付近では切替回数と判定の遅れを比較できます。

[NE周期比と独立位相の比較](tests/README.md#sync-checks)では、直前3周期の中央値を使った異常検出と、模擬した720度基準によるG位置の照合を試せます。実機用の閾値と基準信号は未確定で、ボードでは両検査とも無効です。

[回転域・入力異常・時間不足の評価](tests/README.md#engine-sweep)では、300～8,000 rpmの模擬入力を使い、角度誤差と未実行件数を分けて集計します。500 rpm境界での方式切替の反復、NE歯数が一時的にずれたまま同期が維持される条件、高回転での点火時間不足を再現しています。数値は試験専用です。

[噴射・点火の統合シミュレーション](tests/README.md#engine-simulation)は、同じ模擬NE/G・センサ値・時計を両方の計画に渡します。加減速、停止・再始動、同期喪失を再生し、イベントを時刻順にCSVへ出力できます。[角度誤差の比較試験](tests/README.md#engine-timing)では、固定予約と、直近のNE周期または3周期の中央値で未開始予約を更新する方式を比較できます。既定は固定予約です。

[噴射のホスト試験](tests/injection_fuel_test.c)では、模擬NE/Gとセンサ値、確定済みのVE・目標λマップから燃料量を計算し、仮想タイマでA・Bの噴射開始と終了を検証します。ボードの処理からこの模擬時計は呼び出しません。

[点火の論理モデル](Core/Inc/ignition_plan.h)では、確定した点火マップと外部指定のドウェル表から通電開始・点火時刻を求めます。ホスト試験用で、IGT波形は生成しません。停止時に通電中の処置や再許可条件は未決です。

ADCはセンサ別の生値と取得成否を公開し、PC10/PB7の試作用トグルは無効化しました。追加した計算・予約モジュールは実出力に未接続です。点火出力・ISCV・設定通信・Flash保存や物理量校正は未確定仕様の回答待ちで、実機用ファームウェアの完成を意味しません。

初期の接続試験はWindows 11、利用可能なTunerStudio MS無料版、NUCLEO-F446RE搭載ST-LINKの[仮想COMポート](tests/README.md#win11-vcp)を使います。NE未取得時の[初回設定](tests/README.md#initial-setup)には専用整備モードと始動防止を必須とし、独立した停止確認を含む許可条件をホストで検証しました。

`STARLET_TS_BENCH=ON` は[識別・分割読出しの通信試験](tests/README.md#ts-readout)専用です。USART2から試験用固定3表だけを返します。同期ベンチとは独立で、どちらも既定OFFです。設定RAMの書込み、Flash保存、実出力は行いません。実ボードとTunerStudio MSの接続は未検証です。

[停止中のマップ編集](Core/Inc/ts_edit.h)は、既存のVE・目標λ・点火進角の軸やセルを作業用RAMで変更し、読戻し後に一括確定または取消できます。ホスト試験用の内部APIです。USART2は引き続き読出し専用です。

[二重保存・起動時復旧の論理モデル](Core/Inc/ts_burn.h)では、3表を世代ごとにまとめ、別々の配列を保存先として電源断を模擬できます。実Flashの消去・書込み、リンカ領域の予約、実機での起動時読込みは行いません。

- [実装状況とAPIの利用契約](Docs_design/IMPLEMENTATION_STATUS.md)
- [仕様追加確認リスト](Docs_design/IMPLEMENTATION_CONFIRMATIONS.md)

## ビルド

必要なツールをインストールし、`cmake`、`ninja`、`arm-none-eabi-gcc`がPATHから実行できるようにしてください。

- CMake 3.22以降
- Ninja
- GNU Arm Embedded Toolchain (`arm-none-eabi-gcc`、`arm-none-eabi-g++`、`arm-none-eabi-objcopy`等)

HAL/CMSISとstartupはSDK依存です。クリーン環境では、STM32CubeF4 v1.28.2を**サブモジュールを含めて**取得し、SDKパスを指定します（ソース生成による既存コードの上書きは不要）。

```sh
git clone --branch v1.28.2 --depth 1 --recurse-submodules --shallow-submodules https://github.com/STMicroelectronics/STM32CubeF4.git ../STM32CubeF4
cmake --preset Debug -DSTM32CUBE_F4_PATH=../STM32CubeF4
cmake --build --preset Debug
```

既にCubeMX 6.14.1 / STM32Cube FW_F4 V1.28.2から生成した`Drivers/`と`startup_stm32f446xx.s`がある場合は、SDKパスを省略できます。再生成時はUSER CODE外の追加処理とCMake変更を差分で確認してください。依存SDKをリポジトリへ同梱する必要はありません。取得したSDKは独自のライセンスに従います。

Releaseビルドは次のとおりです。

```sh
cmake --preset Release -DSTM32CUBE_F4_PATH=../STM32CubeF4
cmake --build --preset Release
```

ELF成果物は`build/Debug/stm32_starlet_ecu.elf`または`build/Release/stm32_starlet_ecu.elf`に生成されます。現在の設定には書き込み・実機動作確認の手順は含まれていません。

## 安全上の注意

### GPIO同期入力のベンチビルド

`STARLET_SYNC_BENCH`は既定でOFFです。信号発生器用のGPIO同期取得を有効にする場合は次のようにビルドします。

```sh
cmake --preset Debug -DSTM32CUBE_F4_PATH=../STM32CubeF4 -DSTARLET_SYNC_BENCH=ON
cmake --build --preset Debug
```

NE=PC6/CN10-4の立下り割り込み、G1=PB8/CN10-3、G2=PB9/CN10-5、TIM5=1 MHzの時刻基準を使います。TIM2は既存試作処理用のままです。入力は整形済み3.3 V信号を前提とします。NE周期500〜100000 µs、停止250000 µsは信号発生器用の仮設定であり、実機用の確定値ではありません。通常構成へ戻す場合は`-DSTARLET_SYNC_BENCH=OFF -DSTARLET_TS_BENCH=OFF`を指定します。

イベントキューは64件で、mainのADC試作処理の前後に同期サービスを実行します。`engine_sync_board_status()`で同期状態・キュー占有数・欠落数・停止回数を取得できます。詳細は[ソフトウェア設計書](Docs_design/ECU_Software_Design.md)を参照してください。

### 現状の接続制限

**現状のファームウェアをインジェクタ、イグナイタ、車載ハーネスまたはエンジンへ接続しないでください。** PC10/PB7の試作トグルと誤ADCチャネルは修正しましたが、出力ドライバ・非作動極性・センサ回路・実機校正は未確定です。追加計算・論理予約は実出力に接続していません。必要な回答は[確認リスト](Docs_design/IMPLEMENTATION_CONFIRMATIONS.md)に記載しています。

開発初期の確認は、信号発生器と模擬負荷を使うベンチ試験を前提とします。同期喪失時や過回転時の出力動作には安全審査が未完了の項目があり、実機で有効化できる仕様として承認されていません。

## ドキュメント

- [ECU要求仕様・開発ステップ・端子整合レビュー](Docs_design/ECU_Requirements_Specification.md)
- [ECUソフトウェア設計（GPIO入力・割り込み・同期処理）](Docs_design/ECU_Software_Design.md)
- [NUCLEO-F446RE ピンマップ（Markdown）](hardware/pinmap.md)
- [NUCLEO-F446RE ピンマップ（CSV）](hardware/pinmap.csv)
- [STM32CubeMX設定](stm32_starlet_ecu.ioc)
- [NUCLEO-F446RE ユーザーマニュアル](Docs_mcu/um1724-stm32-nucleo64-boards-mb1136-stmicroelectronics-1.pdf)
- [STM32F446xx リファレンスマニュアル](Docs_mcu/rm0390-stm32f446xx-advanced-armbased-32bit-mcus-stmicroelectronics.pdf)



## ホスト試験

C11コンパイラとPython 3があればSDK・CMakeなしで実行できます。

```sh
python3 tests/run_host_tests.py
```

詳細は[tests/README.md](tests/README.md)を参照してください。
