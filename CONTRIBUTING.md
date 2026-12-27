# Contributing to Jiepp

Thank you for your interest in contributing!

## Build & Test

Ensure you have all [prerequisites](README.md#ビルド前提--prerequisites) installed, including **Flex** and **Bison** (see README for installation commands).

**Windows (PowerShell):**

```powershell
git clone https://github.com/yunos0987/jiepp.git
cd jiepp
git submodule update --init --recursive
.\vcpkg\bootstrap-vcpkg.bat -disableMetrics
cmake --workflow --preset windows-clang-ninja-debug
```

**Linux / WSL:**

```bash
git clone https://github.com/yunos0987/jiepp.git
cd jiepp
git submodule update --init --recursive
./vcpkg/bootstrap-vcpkg.sh -disableMetrics
cmake --workflow --preset linux-makefiles-debug
```

正確なプリセット名・コマンド・テストの注意点（Release ctest が必須なケース、サンドボックスビルド等）は [AGENTS.md](AGENTS.md) を参照してください。詳細なビルド手順は [README.md](README.md) にもあります。

### VSCode でのワークフロー / VSCode Workflow

CMake Tools 拡張を使用している場合、CMakePresets.json が自動検出されます。ステータスバーからプリセットを選択すると、configure・build・test を GUI から実行できます。開発時は `windows-clang-ninja-debug` (Windows) または `linux-makefiles-debug` (Linux/WSL) をお勧めします。

## Pull Requests

1. Fork the repository and create a feature branch.
2. Make your changes with clear, minimal commits.
3. Ensure all tests pass:
   - Windows: `ctest --preset windows-clang-ninja-debug`
   - Linux: `ctest --preset linux-makefiles-debug`

   The run includes `doc_codes_check` (label `docs`, needs Python 3). Rules for the documents: SPECIFICATION.md describes behavior. Every top-level `*.md` points at a diagnostic by its code (`PPnn`), not by its internal name (the `Issue::Code` enumerator name; the codes and their descriptions are in `src/env/issue_codes.def`). SPECIFICATION.md, README.md and SECURITY.md do not write the default value of an option as a number (`jiepp --help` and the code are the source of truth). `doc_codes_check` (`tools/check_doc_codes.py`) checks the code part, in every top-level `*.md` (CHANGELOG.md only up to its first release heading, i.e. Unreleased): every `PPnn` is in the .def, every .def entry has a description, and no internal name of a code is written bare in backticks outside a fenced code block. It does not check default values.

   ARCHITECTURE.md does not repeat what the comments next to the code say. It describes the overall picture, the reasons, and how the modules relate to each other; a function-level explanation goes in the comment on that function's declaration or definition.
4. If your change could affect preprocessing behavior, also run a Release ctest at least once (`ctest --preset windows-clang-ninja-release` or `ctest --preset linux-makefiles-release`) — the `*_TimingGuard` tests and a few others are registered only in a Release build (see [AGENTS.md](AGENTS.md#test)).
5. Open a pull request with a description of your changes.

## Code Style

- C++23.
- Follow existing naming conventions: `snake_case` for functions/variables, `PascalCase` for classes.
- Getter+setter pairs use `get_*`/`set_*`; read-only getters omit the `get_` prefix.

## Adding Tests

Tests live in `tests/` and use Google Test. Group related tests in the appropriate subdirectory (`constfold/`, `core/`, `env/`, `jiepp/`, `loader/`, `macro/`, `util/`). The shared assertion helpers live directly at `tests/test_helper.hpp` (not in its own subdirectory); the e2e helper `run_e2e()` is in `tests/jiepp/test_jiepp_command.cpp`. Helpers for one module live in that subdirectory's `*_test_helper.hpp`; add a helper there (or to `tests/test_helper.hpp`) instead of copying it into a second test file.

In a fixture derived from `JieppTest` (`tests/test_helper.hpp`), check the diagnostics a test reports with `code()`, `codes()`, `codename()`, `codenames()`, `message()`, `messages()` or `diags()`. Each of these consumes every diagnostic collected so far: call one right after each step that reports a diagnostic, or check them all at the end by comparing `codes()` / `messages()` with the full list in order. A diagnostic left unchecked fails the test in `JieppTest::TearDown()` (the failure message lists it; `pending()` shows it without consuming it; after a fatal failure the check is skipped). A test that expects no diagnostic needs no trailing `EXPECT_TRUE(empty())`. Tests that start `jiepp` as a child process (fixtures derived from `CliRunnerTest`, which derives from `JieppTest`) are in effect outside this check: the child writes its diagnostics to its own standard error, not to the fixture, so check that output yourself.

## Boost.Preprocessor テスト入力の更新 / Updating the Boost Test Corpus

`tests/jiepp/input/boost/preprocessor/` は上流の [boostorg/preprocessor](https://github.com/boostorg/preprocessor) を `tools/convert_boost_pp.py` で jiepp の構文に機械変換したものです（現在は Boost 1.92.0）。手で編集しないでください。変換規則はスクリプトの先頭に書いてあります。

```bash
git clone --depth 1 --branch boost-1.92.0 https://github.com/boostorg/preprocessor <dir>
python tools/convert_boost_pp.py <dir>/include/boost/preprocessor tests/jiepp/input/boost/preprocessor
python tools/convert_boost_pp.py --check <dir>/include/boost/preprocessor tests/jiepp/input/boost/preprocessor
```

演算子は 1 個ずつ置き換えるので、C と jiepp で結合の仕方が異なる式（括弧のない `&`・`|`・`^` と比較や `+`・`<<` などの混在、比較の左辺の `!x`。SPECIFICATION.md §6.2）は意味が黙って変わります。スクリプトはそうした `#if`・`#elif`・`#define` を `precedence:` の行で標準エラーに出し、終了コード 1 を返します（ファイルは書き出します）。出た場合は変換結果を確かめ、必要なら変換規則を足してください。

更新後は ctest で `BoostPreprocessorIntegration` を実行し、出力が変わった場合は「テスト期待値（ゴールデン）の更新」の手順で `tests/jiepp/output/boost.*` を更新します。

## アイコンの更新 / Updating the Icon

`jiepp.exe` のアイコン `src/jiepp/jiepp.ico`（`src/jiepp/jiepp.rc` で Windows のビルドに組み込む）と `docs/jiepp-icon.svg` は、`tools/make_icon.py` の中の図から生成します。手で編集せず、スクリプトの図（16・20・24 px は手描きのピクセル図 `PIXELS_16`・`PIXELS_20`・`PIXELS_24`）を直して再生成してください。Pillow が必要です。

```bash
python tools/make_icon.py          # 2 つのファイルを書き直す
python tools/make_icon.py --check  # 生成結果と違えば終了コード 1
```

## サンプルの更新 / Updating Samples

`iec_61131-3/samples/` 配下の `.iec` ファイルを変更した場合、`.piec` ファイルを再生成する必要があります。また、ドキュメント内でのサンプル引用と `.piec` 出力が一致することを確認してください。

リポジトリのルートから `jiepp` を直接実行して再生成します。`.piec` の行マーカーには渡した入力パスがそのまま入るので、入力はルートからの相対パスで渡してください。

```powershell
# 1 件
.\build\windows-clang-ninja-release\jiepp.exe iec_61131-3/samples/define.iec -o iec_61131-3/samples/define.piec

# 全件（`_` で始まるファイルはインクルード用の断片なので除く）
Get-ChildItem iec_61131-3/samples/*.iec | Where-Object Name -notlike '_*' | ForEach-Object {
    .\build\windows-clang-ninja-release\jiepp.exe "iec_61131-3/samples/$($_.Name)" -o "iec_61131-3/samples/$($_.BaseName).piec"
}
```

`{#syspath 'lib'}` はディレクティブを含むファイル自身のディレクトリ（この場合 `iec_61131-3/samples`）を基準に解決されるため、`{#syspath}` や `{#sinclude}` を使うサンプルでも追加のフラグは不要です。`jiepp` は成功したときだけ `-o` のファイルを書くので、失敗した入力の `.piec` は元のまま残ります。

再生成後は、テストスイートが pass することを確認し、ドキュメント（SPECIFICATION.md 等）での参照が正確であることを確認してください。

サンプルを追加するときは、`_` で始まらない名前の `.iec` を置いて再生成するだけで、テストや CMake の変更は要りません（`SamplesRegenerateIdentically` が自動で列挙します）。サンプルは警告や情報を出してもかまいませんが、エラーを出してはいけません。`SamplesRegenerateIdentically` は終了コード 0 を求めます。エラーになる使い方（`__assert` の条件が偽になる場合など）は、コメントで説明してください。

## テストの層 / Test Layers

テストは次の 3 層に分けて書きます。1 つのテストは 1 つの層のことだけを確かめます。同じ入力と同じ確認を、複数の層や同じ層の複数のテストに書きません（複数の層のことが混ざったテストは、分けてから層を決めます）。

- **ライブラリ層**（`tests/core/`・`macro/`・`constfold/`・`loader/`・`env/`・`util/`。`preprocess()` などを直接呼ぶ）: 入力テキストに対する出力と診断という挙動は、ここで確かめます。
- **CLI 層**（`tests/jiepp/` のうち `jiepp_command()` を呼ぶテストと `test_option.cpp`）: オプションから挙動への対応（既定値の適用、上限オプションの受け渡しを含む）、終了コード、出力先（`-o`・依存ファイル・標準出力のどれに何を書くか。出力先がデバイスやシンボリックリンクでも同じ）、`-D`/`-U`/`-include` の適用順を確かめます。argv の綴りは `test_option.cpp` で確かめます。作業ディレクトリを基準にしたパスの解決は `CwdGuard` で、標準入力の内容による挙動は `std::cin` の差し替えで、この層に書きます。
- **プロセス層**（`CliRunnerTest` で `jiepp.exe` を子プロセスとして起動するテスト。`tests/jiepp/test_smoke.cpp` ほか）: プロセスでしか起きないことだけを確かめます。標準入出力の実際のバイト（改行の変換、バイナリモード、fd の状態）、スタックの深さ・スレッド・再帰制限、時間制限、子プロセスの作業ディレクトリそのもの、argv から終了コードまでの通し（代表 1 本）です。深い入力は「落ちない」ことだけをここで見て、出力の内容はライブラリ層で見ます。

テストを移す・改名するときは、名前と前処理の条件で決まる実行のされ方を保ちます。テスト名の接頭辞（サンドボックスの ctest は `^(Sandbox|RobustnessTest)` だけを実行する）、`*_TimingGuard` と `CMakeLists.txt` が名前で `RUN_SERIAL` にしているテスト、`NDEBUG`・`JIEPP_SANDBOX`・OS の `#if` です（詳細は [AGENTS.md](AGENTS.md) の Test の節）。

## テスト期待値（ゴールデン）の更新 / Updating Test Goldens

上記のサンプル `.piec` とは別に、`tests/jiepp/` の E2E テスト（`run_e2e()`、`tests/jiepp/test_jiepp_command.cpp`）は `tests/jiepp/output/<testid>.piec` / `.log` / `.d` をゴールデンとして持ち、実際の出力を `build/<preset>/e2e-actual/<TestName>/<testid>.*`（`<TestName>` は gtest のテスト名）に書いて比べます。意図的な仕様変更で期待値を更新するとき、または新しいテストのゴールデンを作るときは、次のようにします。

1. 環境変数 `JIEPP_UPDATE_GOLDEN=1` を付けて対象のテストを実行します。`run_e2e()` は実際の出力をゴールデンに書き（内容が同じファイルは書かない）、書いたパスを `updated golden: <path>` と標準出力に出します。ゴールデンを書いたテストは、更新したことを伝えて**失敗**します（書かなかったテストは通常どおり比べて合格します）。下の `--output-on-failure` で、失敗したテストの出力としてパスが見えます。Debug・Release のどちらのビルドでもかまいません（`.log` は Debug ビルドが付ける `@<ソースファイル>:<行番号>` を除いてから書きます）。終了コードが期待と違うテストは、ゴールデンを書かずに失敗します。環境変数 `CI` が空でないときは、更新せずに失敗します。
   ```bash
   JIEPP_UPDATE_GOLDEN=1 ctest --preset windows-clang-ninja-debug -R JieppCommandTest --output-on-failure
   ```
   PowerShell では変数を残さないよう、実行後に消します: `$env:JIEPP_UPDATE_GOLDEN='1'; ctest --preset windows-clang-ninja-debug -R JieppCommandTest --output-on-failure; Remove-Item Env:JIEPP_UPDATE_GOLDEN`
2. `git diff tests/jiepp/output` で、意図した変更だけであることを確かめます。
3. `JIEPP_UPDATE_GOLDEN` を付けずにもう一度実行し、合格することを確かめます。

## 性能測定 / Benchmark

`bench/` は旧 jiecc 由来の性能測定ハーネスです（`bench/perftest.py`、ケース生成器 `bench/cases/<name>/<name>.py`）。標準ライブラリのみに依存し、`jiepp.exe` を直接起動します。

- **make フェーズ**: `perftest.py make` がケース生成器を実行し、ビルドディレクトリ配下（ソースツリー外）にテスト入力ファイル一式を生成します（実行のたびに出力先ディレクトリをクリアしてから生成）。
- **run フェーズ**: `perftest.py run` が各ケースに対して `jiepp.exe` を `--repeat` 回実行し、実行時間（プロセス起動オーバーヘッドを含む壁時計時間。旧 jiecc の計測方式を踏襲）を TSV に記録します。
- CMake ターゲット: `perf_make`（ケース生成のみ）と `bench`（`perf_make` + `jiepp` に依存し、生成とベンチ実行の両方を行う）。どちらも `ALL` ビルドには含まれず、CI でも実行されません（`perftest_smoke` という高速な自己診断テストだけは通常のテストとして登録してあり、素の `ctest` と CI で実行されます。`ctest -L perf` でこれだけを実行できます）。
  ```powershell
  cmake --build --preset windows-clang-ninja-release --target bench
  ```
- 設定用キャッシュ変数: `JIEPP_PERF_REPEAT`（既定 10）、`JIEPP_PERF_MODE`（`all`|`greedy`|`greedy2`、既定 `all`）、`JIEPP_PERF_RESULTS_DIR`（既定 `<build>/perftest/results`）、`JIEPP_PERF_CASES`（セミコロン区切りのケース名リストで対象を絞り込み、既定は空 = 全ケース。存在しないケース名を含むとエラー終了）。
- TSV 形式: `build/<preset>/perftest/results/stats.<YYYYmmdd_HHMMSS>.tsv`。ヘッダは `case name`, `time_1 [ms]` … `time_N [ms]`, `min [ms]`, `median [ms]`, `mean [ms]`, `stdev [ms]`（小数点以下 3 桁）。
- **実際の使い方に近いケース**: `boost_*` は Boost.Preprocessor のテスト入力を `{#syspath}` で読み込みます（`boost_library_load`: ライブラリ全体の読み込みと再インクルード、`boost_repeat`: `BOOST_PP_REPEAT` の入れ子、`boost_arithmetic`: `BOOST_PP_WHILE` を使う算術、`boost_seq_list`: 長いシーケンスとリスト、`boost_variadic_tuple`: 引数の多い可変長マクロ、`boost_local_iterate`: `{#if}` の連鎖による反復）。`skipped_directive_groups` はスキップされるグループ内の長いディレクティブ、`include_guard_repeat` はガード付きヘッダの繰り返しインクルードです。ボトルネックを探すときは、実行時間より再現性の高い命令数（Linux の `valgrind --tool=callgrind`）が便利です。
- **ケースの追加**: `bench/cases/<name>/<name>.py` に `ns`（サイズのタプル）と `file(o, n)`（または `generate(testid, dirpath)`）を書きます。同じディレクトリにあるほかのファイル（`samefile.dat` など）は入力と一緒にコピーされ、直接は実行されません（拡張子 `.gxxx`・`.gtxt`・`.txt` のファイルは入力として実行されるので、付けないでください）。`perftest.py run` は jiepp の終了コードが 0 以外だと失敗します。固定で渡すのは展開の深さなどの上限だけで、`--max-include-count` と `--error-limit` は既定値のままです。インクルードの回数を上限より少なくし、エラーを出さない入力にしてください（抑制できるコードなら `{#ignore}` を使えます）。`perftest_smoke` は 2 ケースだけの自己診断なので、ケースを足しても変更は要りません。
- 計測値は必ず Release プリセットで取得してください。Debug ビルドでも動作しますが `WARNING` が出力され、数値は代表値になりません。

## リリースの配布物 / Release Packages

GitHub Release に添付する次の 3 つのファイルは、CI（`.github/workflows/release.yml`）が作ります。この 3 つのための手元でのビルドは要りません。`linux-portable-*` の静的バイナリは、このワークフローでは作りません。配布するときは、次の節「静的バイナリの配布」の手順で、手元で作って添付します。

- `jiepp-<タグ>-windows-x64.zip`
- `jiepp-<タグ>-linux-x64.tar.gz`
- `SHA256SUMS.txt`

1. `develop` から `main` への Pull Request を出し、CI（`.github/workflows/ci.yml`。Windows・Linux の Debug・Release の全テストと、サンドボックス版の Release でのサンドボックス用・堅牢性のテスト）が通ってから取り込みます。リリースのために、同じテストを手元でもう一度流す必要はありません。
2. `main` のコミットにタグ `v<VERSION の内容>`（例: `v1.10.0`）を付けて push し、そのタグの GitHub Release を公開します。
3. 公開をきっかけに `release.yml` が動き、タグから `windows-clang-ninja-release` と `linux-makefiles-release`（Ubuntu 22.04）をビルドして、それぞれの全テストが通った後、`jiepp-<タグ>-windows-x64.zip`・`jiepp-<タグ>-linux-x64.tar.gz`・`SHA256SUMS.txt` を Release に添付します。アーカイブの中身は、実行ファイル・`LICENSE`・`README.md` です。タグが `VERSION` と合わないとき、テストが失敗したとき、実行ファイルの `--version` が `VERSION` と違うときは、何も添付せずに失敗します。
4. Actions の「Release binaries」の実行が成功し、Release に 3 つのファイルが付いたことを確かめます。失敗しても Release は公開されたままで、ファイルの無い Release が利用者に見えます。
5. 添付をやり直すときは、Actions の「Release binaries」を `workflow_dispatch` でタグを指定して実行します（同じ名前のファイルを置き換えます）。

`release.yml` を変える Pull Request では、同じビルドとパッケージ作成がその Pull Request のコミットで動き、できたアーカイブは実行の artifact に残ります（Release には何も添付しません）。

## 静的バイナリの配布

`linux-portable-*` プリセットでビルドした静的バイナリを第三者へ配布する場合の手順です。自分のサーバーで使うだけなら不要です（背景は [README の「静的リンクについて」](README.md#静的リンクについて--static-linking-notice)）。glibc は LGPL v2.1 で、§6(d) の方式（対応するソースを同じ場所で提供する）を採ります。

以下の例は Ubuntu です。`<tag>`・`<ver>` などは実際の値に置き換えます。

1. **タグからビルドする。** リリース用タグをチェックアウトし、portable プリセットでビルドして Release の ctest を通します。
   ```bash
   git checkout <tag>
   cmake --workflow --preset linux-portable-release
   # サンドボックス版も配布する場合は linux-portable-sandbox-release
   ```
2. **ビルド環境のバージョンを記録する。** `libc.a` を提供したパッケージが、配布するソースの対象です。
   ```bash
   ldd --version | head -n 1
   dpkg-query -W libc6 libc6-dev
   dpkg -S "$(realpath "$(clang++ -print-file-name=libc.a)")"
   clang++ --version | head -n 1
   clang++ -v 2>&1 | grep "Selected GCC installation"   # 末尾の数字が <n>
   dpkg-query -W libstdc++-<n>-dev libgcc-<n>-dev
   ```
   `realpath` が必要なのは、`clang++` が `/lib/...` という usrmerge 前の経路を返し、`dpkg -S` がそのままでは見つけられないためです。`Selected GCC installation` の行は `.../lib/gcc/x86_64-linux-gnu/11` のように出るので、この例では `<n>` は 11 です。
3. **`licenses/` に文書を集める。**
   - LGPL v2.1: `/usr/share/common-licenses/LGPL-2.1`
   - glibc の著作権表示: `/usr/share/doc/libc6/copyright`
   - glibc の `LICENSES`: 手順 6 で取得するソースの tarball から取り出す
   - jiepp の `LICENSE`
4. **`licenses/BUILD-INFO.txt` を書く。** 次を含めます。
   - jiepp のタグとコミットハッシュ
   - 手順 2 のパッケージ版数とコンパイラ版数
   - 手順 6 のソース tarball の URL
   - ビルドコマンド（手順 1）
   - 再リンクの説明: 「このバイナリは glibc の静的ライブラリを含みます。対応する jiepp と glibc のソースを同じ場所から入手でき、glibc を差し替えて再リンクできます。」
5. **アーカイブ直下に `THIRD_PARTY_NOTICES.md` を置く。** 「このバイナリは GNU C Library (glibc) を LGPL v2.1 の下で静的リンクしている」旨、`licenses/` の案内、ソースの入手先を目立つ形で書きます。
6. **glibc のソースを同じリリースに添付する。** 手順 2 で調べたパッケージと同じ版の、元ソース tarball と Debian/Ubuntu のパッチ tarball を取得します。
   ```bash
   apt-get source glibc=<手順 2 の libc6-dev の版>   # 要 deb-src。またはディストリビューションのソース公開ページから直接取得
   ```
7. **パッケージして公開する。** バイナリ、`licenses/`、`THIRD_PARTY_NOTICES.md` を 1 つのアーカイブにまとめ、手順 6 の tarball と一緒に同じ GitHub Release に添付します。

libstdc++ / libgcc（GCC Runtime Library Exception）と flex / bison の生成コードには、追加の配布義務はありません。

## License

By contributing, you agree that your contributions will be licensed under the [MIT License](LICENSE).
