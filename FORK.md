# Fork Management

FreezGram-PC is the desktop companion to the original [FreezGram for Android](https://github.com/cneqq/freezgram) project. It forks `Bush2021/ayugram`, which builds on `AyuGram/AyuGramDesktop` and `telegramdesktop/tdesktop`.

## Remotes

| Name     | URL                                          | Role                                |
| -------- | -------------------------------------------- | ----------------------------------- |
| `origin` | github.com/cneqq/FreezGram-PC                 | FreezGram-PC                        |
| `upstream` | github.com/Bush2021/ayugram                | Direct upstream                    |
| `ayu`    | github.com/AyuGram/AyuGramDesktop            | AyuGram Desktop upstream            |
| `tg`     | github.com/telegramdesktop/tdesktop          | Desktop client upstream              |

## Forked submodules

These five submodules use forks maintained by Bush2021 or AyuGram.

| Path                | Direct fork                       | Ultimate upstream                    |
| ------------------- | --------------------------------- | ------------------------------------ |
| `Telegram/lib_ui`   | github.com/Bush2021/lib_ui        | github.com/desktop-app/lib_ui        |
| `Telegram/lib_tl`   | github.com/Bush2021/lib_tl        | github.com/desktop-app/lib_tl        |
| `Telegram/codegen`  | github.com/Bush2021/codegen       | github.com/desktop-app/codegen       |
| `cmake`             | github.com/Bush2021/cmake_helpers | github.com/desktop-app/cmake_helpers |
| `Telegram/lib_icu`  | github.com/AyuGram/lib_icu        | github.com/desktop-app/lib_icu       |

When integrating upstream changes, review the pinned revisions alongside the parent changes that use them.

All other ~23 submodules point straight at desktop-app or third-party — let them flow with upstream bumps.

**Never** run `git submodule update --remote` in the main repo. It overwrites hand-picked SHAs with whatever the tracking branch tip happens to be.

## Ayu code surface

Every merge must preserve these paths:

- `Telegram/SourceFiles/ayu/`
- `Telegram/lib_ui/ayu/` (inside the forked lib_ui)
- `Telegram/Resources/art/ayu/`, `icons/ayu/`, `qrc/ayu/`
- `Telegram/SourceFiles/**/*.style` — entries with the `ayu_` prefix (mixed into upstream style files)
- `Telegram/CMakeLists.txt` — lines mentioning `ayu/`

Keep copyright notices and attributions on inherited source files.
