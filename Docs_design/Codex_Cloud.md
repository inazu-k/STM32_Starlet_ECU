# Codexクラウドでの開発

## まずホスト試験を実行する

リポジトリは `inazu-k/STM32_Starlet_ECU`、タスクの開始ブランチとPRの宛先は **`develop`**。GitHubの既定ブランチ `main` には2026-12-26時点の開発内容が入っていない。既存タスクが古い場合は最新の `develop` から新しいタスクを開始する。

リポジトリ直下で次を実行する。Python 3とC11対応のホストコンパイラだけで、通信なし・実機なしで検証できる。STM32CubeMXの再生成は不要。

```bash
git status -sb
git log -1 --oneline
python3 tests/run_host_tests.py
```

この試験はGitHub Actionsの [Host model tests](../.github/workflows/host-tests.yml) でも実行する。CMake 3.22以降とNinjaがあれば `bash tools/check.sh` でも同じ試験を実行できる。ルートのCMakeはArm用で、ホスト用は `tests/` にある。

## 環境設定

既存環境で上記のPython試験が通る場合、ホスト開発用の追加設定は不要。依存物が不足する場合は、Ubuntu系でパッケージを導入できる環境のセットアップスクリプトに下記を設定する。

```bash
set -e
apt-get update
apt-get install -y --no-install-recommends python3 build-essential cmake ninja-build
```

### STM32のクロスビルドも行う場合

上記に続けて以下を追加する。SDKは作業ツリー外に置き、[STM32CubeF4 v1.28.2のサブモジュール](https://github.com/STMicroelectronics/STM32CubeF4/blob/v1.28.2/.gitmodules)のうちデバイス定義とHALだけを取得する。新規の専用ディレクトリを使い、既存の別バージョンを上書きしない。

```bash
apt-get install -y --no-install-recommends git ca-certificates gcc-arm-none-eabi libnewlib-arm-none-eabi
sdk="$HOME/STM32CubeF4-v1.28.2"
if [ ! -e "$sdk" ]; then
    git clone --depth 1 --branch v1.28.2 \
        https://github.com/STMicroelectronics/STM32CubeF4.git "$sdk"
fi
test "$(git -C "$sdk" rev-parse HEAD)" = "$(git -C "$sdk" rev-parse 'v1.28.2^{commit}')"
git -C "$sdk" submodule update --init --depth 1 -- \
    Drivers/CMSIS/Device/ST/STM32F4xx Drivers/STM32F4xx_HAL_Driver
test -f "$sdk/Drivers/CMSIS/Include/core_cm4.h"
test -f "$sdk/Drivers/CMSIS/Device/ST/STM32F4xx/Source/Templates/gcc/startup_stm32f446xx.s"
test -f "$sdk/Drivers/STM32F4xx_HAL_Driver/Inc/stm32f4xx_hal.h"
```

[Codexクラウド環境の公式説明](https://learn.chatgpt.com/docs/environments/cloud-environment)にあるとおり、キャッシュ準備時には既定ブランチが取得される。上記のセットアップはブランチ固有のファイルに依存しない。セットアップ中の `export` は作業セッションに引き継がれないため、SDKを別の場所に置く場合は環境変数欄に `STM32CUBE_F4_PATH` を絶対パスで設定する。エージェント作業中のインターネット接続や専用の認証情報は不要。

### タスク内で検証する

```bash
bash tools/check.sh --firmware
git diff --check
```

ホスト試験に続いて通常構成と同期ベンチ構成を別々にビルドする。成果物は `build/check-arm-OFF/stm32_starlet_ecu.elf` と `build/check-arm-ON/stm32_starlet_ecu.elf`。SDKが欠けていれば失敗する。ホスト試験の結果と区別して報告する。実機書込み・信号計測・TunerStudio接続は行わない。

## クラウドへの依頼例

> AGENTS.mdとDocs_design/IMPLEMENTATION_STATUS.mdを読み、現在のホスト試験を実行してください。対象はQ12の設定管理です。停止確認の失効時に旧設定が保たれることを検証し、不足する回帰試験を追加してください。通信形式・Flash配置・実車校正値は未決のままとし、変更内容、実行した試験、未検証項目を報告してください。

ローカルとクラウドで並行作業するときは対象ファイルを分ける。クラウド側の変更は `develop` 向けPRまたは作業ブランチの差分で確認し、統合後に再度ホスト試験を行う。
