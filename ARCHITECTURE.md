# Architecture / アーキテクチャ

## English Summary

Jiepp is a cross-platform (Windows / Linux+WSL) IEC 61131-3 preprocessor written in C++23, built via CMake presets with vcpkg-managed dependencies (GoogleTest). It handles `#define`, `#include`, `#if`/`#elif`/`#else`/`#endif`, function-like macros with variadic arguments, constant folding, and `#pragma`-style output, across seven tiers — **Loader**, **Macro**, **Core**, **ConstFold**, **Env**, **Util**, **CLI** — detailed below in Japanese. Build and run commands live in [`README.md`](README.md) and [`CONTRIBUTING.md`](CONTRIBUTING.md); this document covers internal structure only.

---

本書は Jiepp の内部構造を開発者向けに説明する。ビルド・実行コマンドは [`README.md`](README.md) と [`CONTRIBUTING.md`](CONTRIBUTING.md) を参照（重複記載しない）。

## プラットフォームとビルド

Jiepp は **Windows** と **Linux / WSL** に対応し、CMake プリセットがコンパイラ・ビルドシステムの差を吸収する。

| プラットフォーム | コンパイラ | ビルドシステム | 主なプリセット |
|---|---|---|---|
| Windows | Clang (`clang++`) | Ninja | `windows-clang-ninja-debug`, `windows-clang-ninja-release`（サンドボックス: `windows-clang-ninja-sandbox-debug`, `windows-clang-ninja-sandbox-release`） |
| Linux / WSL | Clang (`clang++`) | Make | `linux-makefiles-debug`, `linux-makefiles-release`（サンドボックス: `linux-makefiles-sandbox-debug`, `linux-makefiles-sandbox-release`） |
| Linux（サーバー配布） | Clang (`clang++`) | Make | `linux-portable-release`（完全静的リンク）（サンドボックス: `linux-portable-sandbox-release`） |

configure/build/test コマンドは [`README.md`](README.md#ビルドとテスト--build--test) と [`CONTRIBUTING.md`](CONTRIBUTING.md#build--test) を参照。サンドボックスビルド（`*-sandbox-*` プリセット、`JIEPP_SANDBOX=ON`）は「[サンドボックスモード](#サンドボックスモード-jiepp_sandbox)」を参照。

### 依存管理・言語標準・コンパイラ要件

外部依存は [vcpkg](https://github.com/microsoft/vcpkg) で管理する。vcpkg は git サブモジュールで、`vcpkg.json` が依存パッケージ（Google Test）を宣言する。`CMakePresets.json` の `CMAKE_TOOLCHAIN_FILE` が vcpkg ツールチェーンを自動設定する。

- **C++23** (`-std=c++23`)
- Clang 17 以上（Windows / Linux 共通、公式プリセット）。Linux では GCC 13 以上でも可だが、プリセット外の手動設定が必要
- Release ビルドは ThinLTO (`-O3 -flto=thin`) 有効
- `linux-portable-release` は `-static` で libc/libstdc++/libgcc を静的リンク
- 防御的ビルドオプション（`CMakeLists.txt` の `jiepp_harden_target`。`jiepp_lib` / `jiepp` / `jiepp_test` に適用）: Linux は `-fstack-protector-strong`、最適化ビルド（Release 系）のみ `-D_FORTIFY_SOURCE=2`、リンク時 `-z relro -z now`（フル RELRO）。PIE は動的リンクではツールチェーン既定のままで、`linux-portable-release`（完全静的）は非 PIE。Windows は Control Flow Guard（コンパイル `-Xclang -cfguard`、リンク `/guard:cf`）。ASLR（`/DYNAMICBASE`・`/HIGHENTROPYVA`）と DEP（`/NXCOMPAT`）は lld-link の既定で有効

## モジュール構成

実装は **Loader / Macro / Core / ConstFold / Env / Util / CLI** の 7 層。`src/` はこの単位でディレクトリが分かれる。

| ディレクトリ | 主なファイル | 役割 |
|---|---|---|
| `jiepp/` | `main.cpp`, `jiepp.hpp/cpp`, `option.hpp/cpp`（Windows のみ `jiepp.manifest`, `jiepp.rc`, `jiepp.ico`） | CLI: 引数解析・前処理実行・入出力制御 |
| `env/` | `env.hpp/cpp`, `issue.hpp/cpp`, `issue_message.hpp/cpp`, `issue_codes.def`, `symtab.hpp/cpp`, `file_context.hpp/cpp`, `param.hpp/cpp`, `param_constants.hpp`, `lineno.hpp` | `Env` 状態管理と診断出力 |
| `loader/` | `lexer.hpp/cpp`, `token.hpp/cpp`, `hideset.hpp/cpp`, `directive_parser.hpp/cpp`, `directive_token.cpp`, `loader.hpp/cpp` | トークン化・ディレクティブ解析 |
| `core/` | `preprocessor.hpp/cpp`, `directive_handlers.cpp`, `expand.cpp`, `expand_ctrl.cpp`, `expand_subst.cpp`, `builtin_function_macros.cpp`, `line_compaction.hpp/cpp` | ディレクティブ処理・マクロ展開本体（`expand_helpers.hpp`, `preprocessor_internal.hpp`, `builtin_macros.def` も含む） |
| `macro/` | `macro.hpp/cpp`, `macro_builtin.cpp` | `Macro` クラスと組み込みオブジェクトマクロ |
| `constfold/` | `constfold.hpp/cpp`, `constfold_internal.hpp`, `constfold.l`, `constfold.y` | `#if` / `#elif` 式の定数畳み込み |
| `util/` | `path.hpp/cpp`, `text.hpp/cpp`, `iec_61131-3.hpp/cpp`, `stack_guard.hpp/cpp` | `Util` 名前空間の低レベルヘルパー: パス正規化 (`absolute_path()`, `canonical_path()`)、トリム (`ltrim_view()`/`rtrim_view()`/`trim_view()`)、IEC 文字列エンコード (`encode_iec_string()`。行マーカーのファイル名は `$`・`{`・`}` も `$24`・`$7B`・`$7D` にする `encode_line_marker_path()`)、スタック枯渇ガード（`note_stack_base()`/`stack_nearly_exhausted()`。スレッド入口で基点を記録し、`expand()` 入口と `subst_va_opt_content()`（`subst()` の自己再帰の直前）で残量を検査する） |
| `bench/` | `perftest.py`, `cases/<name>/<name>.py` | 性能測定ハーネス（`src/` 外）。CMake `bench` ターゲットが `jiepp` を直接起動して計測（詳細は CONTRIBUTING.md「性能測定 / Benchmark」） |

`Loader::fullpath()` はインクルードパス解決結果を `Util::canonical_path()`（symlink 解決・OS 正規化）で正規化する。この正規化済みパスは `Loader::tokens()` のトークンキャッシュキーと `-M`/`-MM` 依存関係の重複排除に使う同一性キー。見つかったファイルの解決結果は、トークンキャッシュと同じく `Env` の寿命のあいだ `Param` に覚え、同じ候補パスではファイルシステムを見に行かない。見つからなかった候補は覚えない。`{#pragma once}` の処理済みファイルは、パス文字列の集合と、ファイルの実体を表す `Util::file_id`（Windows はボリューム + ファイル ID、POSIX は `st_dev` + `st_ino`）の集合の両方に記録し、別の綴りのパスでも同じファイルと分かるようにする（`src/env/file_context.hpp/cpp`。標準入力などファイルでない入力は記録しない）。

### env/ の内部構成

`Env`（`env/env.hpp`）はプリプロセッサ全体の状態を保持し、3 つの Mixin 基底クラスの多重継承で構成される。

- `Symtab`（`symtab.hpp/cpp`）— マクロシンボルテーブル
- `FileContext`（`file_context.hpp/cpp`）— インクルードスタック・検索パス・行番号・依存関係追跡・`once_files_`（`{#pragma once}` の処理済みパスセット）。行番号は `LineNo`（`env/lineno.hpp`、64 ビット格納・32 ビットラップ、`Issue::LocationEntry`/`Token::line_pragma`/`LineMarker` も同じ型）
- `Param`（`param.hpp/cpp`, `param_constants.hpp`）— リミット値・プラグマスタイル・トークンキャッシュ・`dd_mode_`（`-dD` フラグ）・入力サイズの上限と読んだバイト数（`max_input_bytes_`・`input_bytes_`、`charge_input_bytes()`、`PP67`。`preprocess()` ごとに `reset_input_bytes()`）・名前付きカウンタの値（`counters_`、`counter_value()`/`counter_slot()`。SPEC §12.10）

診断出力（`Issue`, `IssueMessage`）も `env/` が担当（詳細は「[エラー処理 (Issue)](#エラー処理-issue)」）。

### loader/ の内部構成

字句解析ヘルパー: `lexer_comment.cpp`, `lexer_pragma.cpp`, `lexer_literal.cpp`, `lexer_helpers.hpp/cpp`。`.def` マクロ定義も含む。

- `{` と `#` の間に空白・改行・コメントがあると通常のプラグマとして扱われる。空白/改行なら `PP28`警告（展開時に `core/expand.cpp` が出す）
- 閉じていない文字列リテラルは `tokenize()` が `Token::unterminated` を立て（後続リテラルと結合しない）、`PP29`警告は core がトークンを処理するとき（`expand()` 主ループ・関数マクロ引数収集・`preprocessor_detail::lex_operand()`）に 1 回だけ出してフラグを下ろす。無効なグループとメッセージディレクティブでは出さない
- `preprocessor_detail::lex_operand()`（ディレクティブのオペランド・プラグマ本体・マクロが作ったテキストの再字句解析）は `iec3_relex()` を使い、`PP20`・`PP22`・`PP23` をその時点の `Issue` の位置（処理中のディレクティブ/プラグマの位置）から、その文字を書いた行まで下げた位置に出す（SPECIFICATION.md §16）。ソースファイルの字句解析（`iec3_tokens_from_string()`）は自分の行カウンタで位置を積む（`PP20` はコメントの開始行）
- 再字句解析の行（task d1）: `read_pragma_body()` は本体の生の改行を空白に畳み `$` + 改行を捨てるので、本体のテキストには行が残らない。そこで畳んだ場所で、本体の中で行が変わる位置を `LineMap`（`token.hpp`。`lines_before` と昇順の `breaks`）に記録して DIRECTIVE/PRAGMA トークンの `Token::line_map` に持たせる（改行の無い本体では null。ポインタ 1 個の参照カウント付きハンドル `LineMapRef`）。行は `LineMap::line_of()` の二分探索で求める（本体ごとの線形走査ではない。改行と診断が多い本体でも 2 乗にならない。`RobustnessTestRelexLineno.T16_*_TimingGuard`）。ディレクティブは `parse_directive()` が `$` のデコード（`decode_directive_text()` の `DecodeTrace`）に沿って位置を値の座標へ移し、値の表と `PP21` の行を返す。表は `preprocessor_detail::RelexScope`（`dispatch_directive()` がオペランド、`expand_pragma_token()` がプラグマ本体に対して開く）で `lex_operand()` に渡り、`LexOptions::line_map` として字句解析器に入る。表を持つ再字句解析は、作った PRAGMA/DIRECTIVE トークンと閉じていないリテラルに、その範囲の表（`lines_before` 付き）を切り出して持たせる（入れ子のプラグマ、`PP29`、捨てたディレクティブの `PP23` がそれを使う）。18 か所の再字句解析の呼び出し側のシグネチャは変えていない。スコープの無い再字句解析（`-D` の値、マクロが作ったテキスト、`read_header_name()`）は今の位置のまま。マクロの置換リストの中のプラグマ本体（`handle_define()`）と関数マクロの引数の中のプラグマ本体（`expand()` の引数収集）は、`preprocessor_detail::report_pragma_body_issues()` が書いた位置で 1 回だけ字句解析して `PP20`・`PP29` を出し、`Token::pragma_unterminated_reported` を立てて表を捨てる（展開時の再字句解析はこれを見て出さない）。表は診断にだけ使い、出力（行数・行マーカー・空行の圧縮）には関わらない。テキストを書き換える `expand_pragma_token()` の出力と `glue_tokens()` の結果では表を捨てる
- ディレクティブ・プラグマのオペランドの構文判定は `lex_operand()` のトークン列で行い（`{#ignore}`・`{#pragma once}`・`{#pragma push_macro}`・`{#max_*}` など）、生のテキストを文字単位で読む走査を新たに書かない。コメント・`$` エスケープ・文字列の結合と閉じない引用符の扱いを字句解析器と食い違わせないため。`{#max_*}`（`limit_operand_value()`）は、以前のテキストの走査が字句解析しなかったので、`Issue::Ignoring` で `PP20`・`PP22`・`PP23` を止め、`PP29` を出さずに字句解析する（`lex_operand()` の `found_directive` で、取り除いた `DIRECTIVE` があれば不正とする）。パスのオペランド（`{#include}`・`{#sinclude}`・`{#syspath}` は `directive_handlers.cpp` の `read_include_operand()`、`{#line}` は `handle_setline()`）も gcc/clang と同じ規則でトークンで判定する（SPECIFICATION.md §7・§9）。`{#include}` 系は、最初のトークンが閉じた文字列リテラル（`is_terminated_literal()`、トークン 1 個のテキストを `string_literal_end()` で見る）ならそれがパス、`<` なら `read_header_name()` が読むヘッダ名がパスで、どちらもマクロ展開しない。後ろのトークンはマクロ展開して、空白以外が残れば `PP49`。それ以外はオペランド全体を `expand()` し、`expanded_path()` が先頭の文字列リテラルか `<` 〜 `>` のトークン（綴りをつなぐ。コメントは空白 1 個）を取る。`{#line}` はオペランド全体を展開し、数字だけのトークン 1 個（`lineno_token_value()`）、省略可能な閉じた文字列リテラル、その後に何かあれば `PP49` と読む。ヘッダ名は gcc/clang がソースの文字から読むものなので、`read_header_name()` は `<` の後のトークンの綴りを最初の `>` の文字までつなぐ。字句解析器がその `>` をコメントやリテラルの途中で読んでいたときは（`<dir//a.iec>` の `//a.iec>`）、トークンを `>` の後で切り、残りを診断なしで字句解析し直して戻す。各トークンは 1 回だけ読む。`{#include}` 系はヘッダ名のコメントを残すため、`-nC` でもコメントを残して字句解析する（`lex_operand(raw_arg, /*remove_comments=*/false)`）。`__has_include` の被演算子も同じ規則をトークンで判定する（下の「`__has_include`」）。例外はない
- `Token`（`token.hpp`）はトークン 1 個を表す構造体（`text`, `type` 等のフィールド）
- `Token::has_src_line`/`src_line`（`__LINE__` のための物理行。SPECIFICATION.md §12.1）: `type` の後ろにほかの目印と並べた 1 ビットのフラグと、`text` の後ろに `num_of_lines` と並べた 32 ビットの行で、`Token` は 64 バイトのまま（x64 で `std::string` が 32 バイトのとき。MSVC の STL の Debug では 72 バイト。`text` 以外のメンバが 32 バイトを超えると `static_assert` でビルドが失敗する。src/loader/token.hpp 冒頭の「Layout」）。行を持つのは、カウンタの行と違う行に書いたトークンだけ。(1) 関数マクロの引数: `expand()` の引数収集がトークンごとに、それまでの数えていない行数を `src_line` に仮に入れ、呼び出しが複数行にまたがるときだけ `set_argument_src_lines()` が `)` の行以外のトークンに行を付ける。(2) 行の表を持つ再字句解析（複数行のディレクティブのオペランド・プラグマ本体）: `tokenize()` が、テキストの最初の行より下で字句解析したトークンすべてに `Issue::lineno()` + 下がった行数を付ける（`{#define}` の置換リストでは `handle_define()` が消す）。(3) マクロの置換: オブジェクトマクロの置換は名前の行を受け継ぎ（`subst_object_macro()`。ビルトイン `__LINE__` は名前の行で `LineGuard` を張って値を作る）、関数マクロの置換はすべて `)` トークンの行に置き換える（`set_replacement_src_line()`。行が無ければ消す。引数から来たトークンが置換の後ろと作る呼び出しも外側の `)` の行になる、clang と同じ）。`@@` で作ったトークンは行を持たない（`glue_tokens()`）
- 再字句解析の結果は `lex_operand()` が `DIRECTIVE` トークンを取り除き、1 件ごとに `PP23`（補足情報はそのテキスト）を出す。ディレクティブは、ソースの字句解析が読んだ生の `{#` に限り、再字句解析するテキスト（`$` をデコードしたオペランド・マクロの置換リスト・プラグマ本体・`-D` の値）はディレクティブを作らない、という 1 つの規則（SPECIFICATION.md §2「デコードしたディレクティブ」）を 1 か所で保つため。`iec3_relex()` を呼ぶのは `lex_operand()` だけで、オペランド・置換リスト（`handle_define()`、`-D` もここを通る）・`{#token}`・プラグマ本体・`{#else}`/`{#endif}` などの末尾検査はすべてここを通る。取り除かないと、`${#...$}` が `$` と `{#...}` に分かれて展開の途中で実行される（置換リストに入れた場合は使うたびに実行される）。字句解析器が閉じていないディレクティブに足す `}` はトークンのテキストに残る
- `Token::relexed_pragma` は、プラグマ本体の再字句解析（`core/expand.cpp` の `expand_pragma_token()` → `preprocessor_detail::expand_operand_tokens()`）で字句解析器が作った PRAGMA トークンに立つ印で、テキストは字句解析器が作ったままのものに限る。印の付いたトークンの本体を再字句解析するときは、`read_pragma_body()` が本体の中の生の `{` に対する `PP22` だけを出さない（外側の段で同じ文字を報告済みのため。入れ子の `{` N 個で N(N+1)/2 行だった報告が線形になる）

### core/ の内部構成

`preprocessor.hpp/cpp` が主要 API を提供する。

- `setup()` — 組み込みマクロ・型範囲/マスクマクロ・バージョンマクロを登録した `Env` を作る。CLI (`jiepp_command()`) の呼び出しエントリポイント。`predefine_macros`（`-D`）は `apply_define_option()`（`preprocessor_detail::handle_define()`）を通して `{#define NAME VALUE}` と同じ検証・再定義警告付きで登録する（§3, R4/C4）。CLI は `setup()` に `-D` を渡さず、`-D`・`-U` を書いた順に `apply_define_option()`・`apply_undef_option()` で適用する（受け付けられない 1 件は報告・集計して残りを続ける）
- `apply_undef_option()` — `-U NAME` を `preprocessor_detail::handle_undef()` を通して `{#undef NAME}` と同じ検証で処理する（R4/C4）
- `expand()`（ファイルパス版オーバーロード） — `Loader::fullpath()`/`Loader::tokens()` で対象ファイルを解決・読み込み、`expand_reversed()` に委譲（利用元は「データフロー」参照）
- `expand()`（トークン列版オーバーロード） — Prosser のアルゴリズムに基づく展開の主ループ。トークン列を受けマクロ展開・ディレクティブ処理して出力トークン列を返す。本体は `preprocessor_detail::expand_reversed()`（`expand.cpp`、宣言は `preprocessor_internal.hpp`）
- `expand_detail::subst()`（`expand_subst.cpp`） — マクロ本体への引数の置換・`@`（文字列化）・`@@`（連結）・`__VA_OPT__` を処理する。本体はコピーせず `std::span` で受け、マクロが定義時に持つ `VaOptSpan` 表（`macro.hpp`）の対応する部分範囲と組で渡す。`__VA_OPT__(…)` の中身は本体の部分範囲として再帰的に置換し、コピーも再走査もしない。可変長引数が空かどうかは `va_args_empty()` が O(1) で判定する（`select_arg()` と同じ結合処理 `join_va_args()` を最初のトークンで打ち切る。区切りの規則は 1 か所だけにある）。`@@` の被演算子かどうかは隣のトークンが `GLUE` かどうかだけで決める（`normalize_glue()` が `GLUE` の隣の空白を必ず除くため。Debug ビルドでは定義時に表明する）。ユーザー定義オブジェクトマクロの本体は参照で渡し、使うたびにコピーしない。2 回以上書かれた仮引数を `@` で文字列化した結果は、呼び出しごとのメモ `ArgExpansionMemo::stringized` に保存し、1 回の呼び出しで 1 回だけ文字列化する（`@__VA_ARGC__` は可変長引数と同じスロットを指すため、キャッシュを引く前に判定する）。`__VA_OPT__` の扱いは仮引数の有無で決まる。仮引数のあるマクロ（可変長引数でないものを含む）では、可変長引数が空でなければ中身を置換し、空か可変長引数がなければ捨てる。仮引数のないマクロ（`formal_params` が空: `F()`・オブジェクト形式マクロ・組み込みの置換）では普通の識別子として出力し、`@` の直後でも `PP31` を出さずに `@` を残す（clang と同じ）。仮引数のないマクロの `@` は、後に何が続いても普通のトークンとして残す。仮引数のある関数マクロの `@` の後がパラメータでなければ、`handle_define()` が定義時に `PP31` で拒否するので、`subst()` の `PP31` はコードで直接作った `FunctionMacro` でだけ起きる。`a @@ @b` の右辺の文字列化と `@b` は同じ `stringize_operand()` で作る。仮引数の実引数を展開したら（`expand_argument_into()`）、`end_argument_expansion()` がその中で展開したマクロの名前をハイドセットから外す（展開されずに残った同名の識別子と、呼び出しの時点で持っていた名前は残す。§3.7）。Prosser のアルゴリズムのままだと、`DEFER`/`EXPAND` で引数の展開結果を再走査するときに、終わったマクロまで禁止していた。`__VA_OPT__` の空の判定（`va_opt_active()`）は可変長引数を展開した結果で行い、その展開は `ArgExpansionMemo` で `__VA_ARGS__` と共有する（`__VA_OPT__` も可変長引数の 1 回の使用として `compute_arg_slots()` が数える）。展開の境界（置換結果の先頭・後ろ、実引数の前後、連結の失敗）では、`subst()`・`expand()` がトークンに `Token::expansion_edge` を付け、`expand()` がそのトークンを出力する直前に `space_before_edge()` が `iec3_needs_space()`（`loader/lexer.cpp`）で前後の数トークンを字句解析し、トークンの区切りが変わるなら空白 1 個（`line_filler` 付き。文字列化では区切りに数えない）を置く（§3.9）。展開結果をテキストとしてつなぐ所（`expand_operand_text()`・`expanded_path()`・`__error`/`__assert` の `expand_message()`）は、この空白（`Token::is_edge_space()`）を入れない。`{#token}` の出力は、先頭の印を外し、後ろに空の空白トークンを置いて、前後の境界にしない。ディレクティブの後へ境界を持ち越すのは、ディレクティブが何も出力しなかったときだけ
- `preprocess()` — ストリーム/ファイルパス向け簡易 API。CLI は使わず、主に `tests/test_helper.hpp` が利用。呼び出しごとに `Env` の展開ステップ数・実行した include の回数・入力バイト数・エラー件数を `reset_expansion_steps()`・`reset_include_count()`・`reset_input_bytes()`・`reset_error_count()`（`env/param.hpp`）で 0 に戻す。`expand()` はこの 4 つを戻さないので、同じ `Env` で `expand()` を直接呼ぶライブラリ利用者は自分でこれらを呼ぶ（`preprocess_text()` は `preprocess()` を通すので同じく戻る）
- `preprocess_text()` — 文字列を `preprocess()` に通してマクロ展開後の文字列を返す公開 API。空行圧縮（`compact_blank_lines()`）込みで、ディレクティブのオペランド再展開には使わない
- `preprocessor_detail::expand_operand_tokens()`/`expand_operand_text()` — ディレクティブのオペランド（`{#if}`/`{#elif}` の条件式、`{#line}`/`{#include}`/`{#sinclude}`/`{#syspath}` のオペランド、メッセージ本文）と通常のプラグマ本体をマクロ展開する。空行圧縮を一切行わない点が `preprocess_text()` との違いで、圧縮は最終出力に対する後処理であり、オペランドのテキスト自体に行マーカーが混入するのを防ぐ（詳細は「データフロー」）。`{#string}`/`{#wstring}` だけは `expand_operand_tokens()` の結果を `expand_operand_text()`（単純連結）ではなく `expand_detail::stringize_text()`（文字列化の空白圧縮規則、`expand_subst.cpp`、§4.1）に通す
- `dump_macros()` — `env` のユーザー定義マクロを `{#define ...}` 形式で書き出す。`-dM` の実体
- ビルトイン関数マクロ `__error`/`__assert`（SPEC §12.9）、`__counter`/`__counter_peek`/`__counter_set`（SPEC §12.10）、`__nosplit`（SPEC §12.11）、`__xmlattr`/`__xmltext`（SPEC §12.12）と `__arg_lhs`/`__arg_rhs`/`__arg_dir`（SPEC §12.13）— `expand()` の関数マクロ呼び出しの分岐を `FunctionMacro` と `BuiltinFunctionMacro` で共有する（`(` の検索、引数の収集、`[...]` のカンマ保護、引数内ディレクティブ、`PP34` の回復、行番号の計算は同じ）。最後の段だけが異なり、`FunctionMacro` は `subst()`、ビルトインは `invoke_builtin_call()` から `invoke()` を呼ぶ。`invoke()` の実装は `builtin_function_macros.cpp`

### macro/ の内部構成

`Macro` クラス（`macro.hpp/cpp`）はオブジェクト形式・関数形式マクロの定義を表現する（パラメータ一覧・本体トークン列を保持）。`BuiltinFunctionMacro`（`ErrorBuiltin`/`AssertBuiltin`/`CounterBuiltin`/`CounterSetBuiltin`/`NosplitBuiltin`/`XmlBuiltin`/`ArgSplitBuiltin`）は関数マクロと同じ形で呼び出すビルトイン。`macro_builtin.cpp` は `__LINE__`/`__FILE__`/`__COUNTER__`/`__TIMESTAMP__`/`__BASE_FILE__`/`__FILE_NAME__` 等、値が動的に決まる組み込みオブジェクトマクロを実装する。`TimeStampMacro` はファイルシステムにアクセスするため `JIEPP_SANDBOX` ビルドでは空文字列を返すスタブに切り替わる。

### jiepp/ の内部構成

- `main.cpp` — `parse_args()` を呼び `jiepp_command()` を実行するエントリポイント
- `jiepp.hpp/cpp` — `int jiepp_command(const JieppOptions& opts)`: `JieppOptions` に基づく前処理の実行
- `option.hpp/cpp` — `JieppOptions` 構造体 + `DepMode` enum + `parse_args()` + `define_macro_option()`

`main.cpp` は `main()` 本体に加え、スタックの確保（`--recursion-limit`）、Windows の標準出力のバイナリモード化、最上位の例外処理（ワーカースレッドを含む）を担う（それぞれ `main.cpp` のコメントを参照）。Windows ではさらに次を使う。

- Windows のアプリケーションマニフェスト `src/jiepp/jiepp.manifest`（`activeCodePage=UTF-8`）。`CMakeLists.txt` の `if(WIN32)` の中で `target_sources(jiepp PRIVATE …)` に足すと、CMake が lld-link に `/MANIFESTINPUT:` を渡し、リンカーが既定の `asInvoker` のマニフェストと合成して `RT_MANIFEST`（ID 1）として埋め込む（マニフェストは `.rc` に書かない。CMake の規則が `/MANIFEST:EMBED` を付けるので ID が重なる。`src/jiepp/jiepp.rc` はアイコン `1 ICON "jiepp.ico"` だけを持ち、`jiepp.ico` は `tools/make_icon.py` が作る）。Windows 10 version 1903 以降では、これで `main(int, char**)` の `argv` と、`fs::path(std::string)`・`std::ifstream`/`std::ofstream` の名前・`generic_string()`・`fs::current_path()` などの narrow 文字列が UTF-8 になる。`src/` のコードは変えていない。`jiepp_test` には入れない: ライブラリを呼ぶインプロセスのテストは、一般の呼び出し元と同じ ANSI コードページ（ローカルは 932、CI は 1252）で動かす。1903 未満ではマニフェストが無視され、ANSI のままになる。コンソールのコードページは変わらない（表示は `chcp 65001` が要る）。確認は 2 段で行う: `llvm-readobj --coff-resources` で `MANIFEST (ID 24)` の下が `Name: (ID 1)` 1 個、生のバイト列で `activeCodePage`・`>UTF-8</activeCodePage>`・`asInvoker` を調べる（`llvm-readobj` の 16 進ダンプは文字列が行をまたぐので grep できない）

`JieppOptions`（`src/jiepp/option.hpp`）は CLI オプションを集約した構造体。主なフィールド（詳細はヘッダ参照）:

- 入出力: `input_filepaths`, `output_filepath`, `disppath`（表示用パス。既定値・stdin 時の挙動は [SPECIFICATION.md §13](SPECIFICATION.md#13-cli-リファレンス--cli-reference)）
- マクロ: `macro_options`(`-D`・`-U`), `include_filepaths`(`-include`), `syspaths`(`-I`), `system_paths`(`-isystem`。SPECIFICATION.md §7.11)
- 上限値: `max_include_depth`, `max_expansion_depth`, `max_expansion_steps`(`--max-expansion-steps`、展開の仕事量の上限・`PP64`・ディレクティブなし), `max_include_count`(`--max-include-count`、実行した `{#include}`/`{#sinclude}` の回数の上限・`PP66`・ディレクティブなし。CLI は Env 1 個で実行全体を数える), `max_input_bytes`(`--max-input-bytes`、読み込む入力の合計バイト数の上限・`PP67`・ディレクティブなし), `error_limit`(`--error-limit`、エラー件数の上限・`PP65`・ディレクティブなし), `max_if_nesting`, `max_blank_lines`, `recursion_limit`
- 依存関係: `dep_mode`(`-M`/`-MM`), `dep_file`(`-MF`), `dep_targets`(`-MT`・`-MQ` を書いた順に並べた `std::vector<DepTarget>`), `MD`/`MMD`(`-MD`/`-MMD`)
- 出力形式: `pp_output_pragma_style`, `no_line_markers`(`-P`), `dM`(`-dM`), `dD`(`-dD`), `remove_comments`(`-nC`)
- 診断: `silent`, `suppress_warnings`(`-w`), `werror`(`-Werror` / `-Wno-error`。後勝ち), `warnings`(`-W<name>` / `-Wno-<name>` / `-Werror=<name>` / `-Wno-error=<name>` をコマンドラインの順に並べた `std::vector<WarningOption>`)

### constfold/ の内部構成

- `constfold.hpp` — 公開 API: `eval_const_expr()`（`#if` 式文字列を評価して真偽を 0/1 で返す）と `eval_const_value()`（型付きの値 `cf::ConstValue` と、失敗した最初の診断のコードを返す。`__assert` と `__counter_set` が使う）
- `constfold.cpp` — 両 API が共有する評価の実装。生成された parser/scanner の定義をヘッダ経由で利用。`eval_const_expr()` は `{#if}` 向けの従来の結果（構文エラー・型エラー・空の式は 0、それ以外は値の真偽）を変えない
- `constfold_internal.hpp` — 型定義（`ValueKind`, `BitKind`, `CfValue`, `bit_mask`）、失敗コードの記録 `cf_failure_code`/`cf_note_failure()`、値に依存する診断の `cf_value_diag()`（SPEC §6.4）。リテラルの誤り、単独の 2^63、`PP50`、`PP51` / `PP52` の構文エラーは値に依存しないので、評価されない被演算子の中でも出る
- `constfold.l` — Flex ソース → ビルド時に `constfold_scanner.cpp` を生成
- `constfold.y` — Bison ソース → ビルド時に `constfold_parser.cpp` を生成

対応する演算子・優先順位は [`SPECIFICATION.md` §6.2](SPECIFICATION.md#62-演算子の優先順位--operator-precedence)、型規則は [§6.3](SPECIFICATION.md#63-型の規則--type-rules) を参照。生成された `constfold_scanner.cpp`/`constfold_parser.cpp` はリポジトリに存在せず、CMakeLists.txt の `FLEX_TARGET`/`BISON_TARGET` がビルド時に生成し `JIEPP_SOURCES` に別の翻訳単位として追加する。

`__has_include` は gcc/clang と同じく条件式の展開の中で働く演算子で、`expand()`（`expand.cpp`）の専用の分岐 `expand_has_include()` が 1/0 にする。被演算子の `)` が見つからないときの探索は `work` の終わりまで読み、その分を作業量（`PP64`）に数える。`"path"` 形式は INCLUDE 検索、`<path>` 形式は SINCLUDE 検索を使用。

## エラー処理 (Issue)

`Issue`（`src/env/issue.hpp/cpp`）が診断出力と例外送出を一元管理する。

- 診断は `Issue::happen(code, context)` で発生させる。`ISSUE(CODE, ...)` は `Issue::happen(Issue::Code::CODE, ...)` の短縮形で、呼び出し位置の `std::source_location` を自動で渡す（Debug ビルドは末尾に `@file:line` を付ける。`issue_message.cpp` の `#ifndef NDEBUG` 分岐）。`[[noreturn]]` な `Issue::fatal()`／`FATAL()` は `happen(Code::FATAL, ...)` の後 `throw std::logic_error("unreachable")` する
- 例外を送出するかどうか（中断集合）は `Issue::aborts(code)` だけで決まる（CLI もライブラリも同じ）。中断集合でない `ERROR` は件数に数えて処理を続ける
- エラー件数は 2 系統で数える: プロセス全体の件数（`Issue`。CLI の終了コードはこれで決まる）と、`Env` ごとの件数（ライブラリの入口が集め、`Env::error_count()` で読む）
- 中断集合・件数とその上限・`--silent`/`{#ignore}`・終了コードと出し分けの規則は [SPECIFICATION.md §16](SPECIFICATION.md#16-エラーコード一覧--issue-code-reference)「処理の継続と中断」、実装の詳細は `src/env/issue.hpp` のコメントを参照

エラーコード定義（Issue Code X-macro）: `src/env/issue_codes.def` に全エラーコードを 5 フィールドの X-macro で 1 行 1 コードに定義する。5 番目の `description` は文書用の説明（SPECIFICATION.md §16 は表を持たずこのファイルを指す）で、どの展開も使わないのでバイナリには入らない。

```cpp
// JIEPP_ISSUE_CODE(enum_name, id, severity, message_str, description)
JIEPP_ISSUE_CODE(FILE_NOT_FOUND, 11, ERROR, "No such file or directory", "ファイルが見つからない")
```

`Issue::Code`/`Issue::Severity` enum を生成する。ID は `PP` + 2桁ゼロパディング（例: `PP11`）。番号帯によるカテゴリ分けは [SPECIFICATION.md §16](SPECIFICATION.md#16-エラーコード一覧--issue-code-reference) を参照。

## 組み込みマクロの責務分離

GCC/cpp 同様、組み込みマクロの定義責務をプリプロセッサとコンパイラで分離する。

| 責務 | マクロ例 | 定義元 | GCC での対応 |
|---|---|---|---|
| プリプロセッサ識別 | `_JIEPP` | jiepp 自身 (`builtin_macros.def`) | `__GNUC__` — cpp 自身が定義 |
| プリプロセッサのバージョン | `_JIEPP_VER`, `_JIEPP_FULL_VER`, `_JIEPP_VERSION` | jiepp 自身（`core/preprocessor.cpp` の `setup()` が CMake のプロジェクトバージョンから生成） | — |
| ターゲット型情報 | `__SINT_MIN__`, `__UINT_MAX__` 等 | jiepp 自身 (`builtin_macros.def`) | `__SIZEOF_INT__` 等 — cpp が定義 |
| コンパイラ識別 | `_JIECC`, `_JIECC_VER` 等 | jiecc が `-D` で渡す | gcc が cpp を呼ぶ際に渡すフラグ |
| ベンダー固有 | `_OMRON` 等 | 呼び出し元が `-D` で渡す | ユーザー定義 (`-D`) |

**原則**: jiepp は「自分が何者か」だけを知り、「誰に呼ばれたか」は呼び出し元が教える。

## データフロー

入力（ファイル or stdin）→ `lexer` → `core::expand()`（ディレクティブ処理・マクロ展開）→ `line_compaction`（空行圧縮）→ 出力（ファイル or stdout）。処理の流れ:

1. `jiepp/main.cpp` が `parse_args()` で引数を解析して `jiepp_command()` を呼ぶ（スタック確保・標準出力のバイナリモード化は `main.cpp`）
2. `jiepp_command()` が `Env` を構築し、`-include` の展開とトップレベル入力の `expand()`（ファイルパス版。標準入力ならトークン列版）を呼ぶ。入力の読み込みは上限付き（`Loader::read_file()` / `Loader::read_stream()`。`loader/loader.hpp`）
3. `core/expand.cpp` がトークン列を走査する。ディレクティブは `directive_parser` → `directive_handlers` が、`#include`/`#sinclude` は `handle_include()`（`directive_handlers.cpp`。再帰的に `expand()` を呼ぶ）が、`#if` 条件式は `constfold` が（`__has_include` は事前解決）処理する。ディレクティブのオペランドは `preprocessor_detail::expand_operand_tokens()` が 1 往復再展開する（内部で `expand()` を呼ぶだけで空行圧縮はしない。`#if` の条件式は `expand_condition()`（`expand_ctrl.cpp`。`-nC` のときは自分で字句解析して `expand()` を呼ぶ）、通常のプラグマ本体は `expand_pragma_token()`（`expand.cpp`）、`{#string}` 系（`handle_stringize()`）と `{#line}`（`handle_setline()`）は `directive_handlers.cpp` から呼ぶ）。`#include`/`#sinclude`/`#syspath` のパスは `read_include_operand()`（`directive_handlers.cpp`）がトークンで判定し、展開が要るときは `expand()` と `expanded_path()` を使う。展開結果をテキストにつなぐ `expand_operand_text()` を使うのは `{#error}`/`{#warning}` などのメッセージ（`handle_message()`）だけ。マクロ参照は `Env` のシンボルテーブルで展開する
4. `-include`/トップレベル入力の展開が中断集合のコード（`Issue::aborts()`）で止まった場合、および中断せず終えても `Issue::error_count_ >= 1` の場合の、標準出力・`-o`・依存ファイルの出し分けと終了コードは [SPECIFICATION.md §16](SPECIFICATION.md#16-エラーコード一覧--issue-code-reference) を参照（`jiepp_command()`/`src/jiepp/jiepp.cpp` が実施。中断時はそれまでの `ots` に空行圧縮をかけたうえで判定する）
5. 中断も未処理エラーもなければ `jiepp::compact_blank_lines()`（`core/line_compaction.cpp`）が `ots` 全体に後処理として 1 回走り、`--max-blank-lines` の閾値を超えて連続する空行と、マクロ展開の改行で出力がソースより進んだ行を行マーカーで整える（規則は `core/line_compaction.hpp`）
6. 出力トークン列をテキスト化して書き出す（`output_filepath` 指定時はファイルへ、なければ stdout へ）。依存ファイル（`-MF`/`-MD`/`-MMD` 自動命名）は `-o` を開く前に書く。書いた後、ファイルはクローズ、stdout はフラッシュして結果を確かめ、失敗は `PP10`（[SPECIFICATION.md §16](SPECIFICATION.md#16-エラーコード一覧--issue-code-reference)）

## サンドボックスモード (`JIEPP_SANDBOX`)

Web サーバーで信頼できない入力を処理する際のコンパイル時セキュリティモード。無効化ディレクティブ・情報の扱い（`__TIMESTAMP__` を空にする等。渡したパスは隠さない）・ランタイム制限は [`SPECIFICATION.md` §14](SPECIFICATION.md#14-サンドボックスモード--sandbox-mode)、ビルドコマンドは [`README.md`](README.md#サンドボックスモード--sandbox-mode) を参照。

設計方針:

- **コンパイル時フラグ**: `#ifdef JIEPP_SANDBOX` で分岐。ランタイムオーバーヘッドなし
- ファイルシステムにアクセスする組み込みマクロ `__TIMESTAMP__`（実装は `TimeStampMacro`、`macro/macro_builtin.cpp`）は空文字列を返すスタブに切り替わる。`__BASE_FILE__`/`__FILE_NAME__` は `__FILE__` や診断メッセージと同じパス情報しか返さないため、通常ビルドと同じ値を返す（空にしない）
- 運用要件（process-per-request 必須の理由・入出力サイズ制限の管理元）は [SPECIFICATION.md §14](SPECIFICATION.md#14-サンドボックスモード--sandbox-mode) の「運用要件」参照

## テスト構成

`tests/` 配下は `src/` と同じモジュール構成:

| ディレクトリ | 内容 |
|---|---|
| `loader/` | 字句解析・トークン化・ディレクティブ解析のテスト |
| `macro/` | マクロ定義・展開のテスト |
| `core/` | プリプロセッサ統合テスト・サンドボックステスト |
| `constfold/` | 定数式評価のテスト |
| `env/` | 環境設定・エラー処理・ロバスト性制限のテスト |
| `jiepp/` | CLI 入出力・エンドツーエンドテスト |
| `util/` | `Util` 名前空間（トリム・パス正規化・IEC 文字列エンコード等）のテスト |

共有ヘルパー（`JieppTest` フィクスチャ等のアサーション補助）は `tests/test_helper.hpp`（専用サブディレクトリなし）。e2e の `run_e2e()` は `tests/jiepp/test_jiepp_command.cpp` にある。モジュールごとのヘルパーは各サブディレクトリの `*_test_helper.hpp`（`core/lineno_test_helper.hpp`、`constfold/constfold_test_helper.hpp`、`loader/lexer_test_helper.hpp`、`jiepp/jiepp_command_test_helper.hpp`）。

- `tests/env/test_robustness.cpp` — 常時有効なロバスト性制限のテスト
- `tests/core/test_sandbox.cpp` — サンドボックス固有テスト（`#ifdef JIEPP_SANDBOX` で囲まれ、通常ビルドではスキップ）
