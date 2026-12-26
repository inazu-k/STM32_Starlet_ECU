# STM32 Starlet ECU 開発ガイド

## 作業開始

- 4E-FTE向けSTM32F446RET6の開発リポジトリ。通常の開発基点とPRの宛先は `develop`。クラウドが作成した作業ブランチは維持する。開始時に `git status -sb` と `git log -1 --oneline` を確認する。
- [実装状況](Docs_design/IMPLEMENTATION_STATUS.md)と対象の[要求仕様](Docs_design/ECU_Requirements_Specification.md)を読む。未決事項は[確認票](Docs_design/IMPLEMENTATION_CONFIRMATIONS.md)のQ番号で管理する。同期は[ソフト設計](Docs_design/ECU_Software_Design.md)、設定通信は[TunerStudio仕様案](Docs_design/TunerStudio_Interface_Specification.md)も参照する。
- 実装と要求に差があれば差分を明示する。未決の校正値、ピン、極性、異常時動作、通信形式、Flash配置を推測で確定しない。テスト値は実車の既定値にしない。

## 実装

- C11。公開APIは `Core/Inc`、実装は `Core/Src`。コメントは日本語とし、HAL非依存の計算・状態管理とボード固有処理を分ける。CubeMX生成箇所はUSER CODE区間を優先する。
- 新しい通常ソースは `cmake/stm32cubemx/CMakeLists.txt` の `MX_Application_Src`、ベンチ限定ソースはルートの `CMakeLists.txt` で登録する。ホスト試験は `tests/CMakeLists.txt` と `tests/run_host_tests.py` の両方に追加する。
- 通常構成は `STARLET_SYNC_BENCH=OFF`。ONは模擬入力による評価専用。実出力や負荷の接続、実機への書込みをホスト試験・ビルドに含めない。

## 検証と引き継ぎ

- リポジトリ直下で `python3 tests/run_host_tests.py` を実行する。Pythonがない場合は `bash tools/check.sh`。どちらもホストCコンパイラを使い、STM32 SDKは不要。
- Armツールと外部SDKがある場合は `bash tools/check.sh --firmware` でホスト試験、通常・ベンチの両ビルドを確認する。[クラウド環境の準備](Docs_design/Codex_Cloud.md)を参照。依存物がない場合もホスト試験は独立して実行できる。
- `git diff --check` と変更対象を確認する。SDK、ビルド生成物、ローカル添付をコミットしない。仕様や進捗が変わった場合は対応する文書を更新し、実行した試験・未検証範囲・残件を報告する。
