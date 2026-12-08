# FreezGram-PC

![Логотип FreezGram](.github/FreezGram.png)

[ [English](README.md)  | Русский ]

FreezGram — неофициальный клиент ТГ для ПК и версия [исходного проекта FreezGram для Android](https://github.com/cneqq/freezgram) для компьютера. Версия для ПК основана на [форке AyuGram Desktop от Bush2021](https://github.com/Bush2021/ayugram).

## Функции и Фишки

- Полный режим призрака (настраиваемый)
- История удалений и изменений сообщений
- Общие для всех аккаунтов исключения из «Шпиона». В настройках FreezGram откройте «Шпион» → «Группы без „Шпиона“», чтобы отключить запись удалений и правок в выбранных группах. Сохранённые ранее записи остаются в истории.
- Кастомизация шрифта
- Режим Стримера
- Локальный телеграм премиум
- Переводчик
- Превью медиа и быстрая реакция при сильном нажатии на тачпад (macOS)
- Улучшенный вид

И многое другое. См. [документацию AyuGram](https://docs.ayugram.one/desktop/) для более подробной информации.

<h3>
  <details>
    <summary>Превью</summary>
    <table>
      <tr>
        <td><img src='.github/demos/demo1.png' width='268' alt='Preferences'></td>
        <td><img src='.github/demos/demo2.png' width='268' alt='AyuGram Options'></td>
        <td><img src='.github/demos/demo3.png' width='268' alt='Message Filters'></td>
      </tr>
      <tr>
        <td><img src='.github/demos/demo4.png' width='268' alt='Appearance'></td>
        <td><img src='.github/demos/demo5.png' width='268' alt='Chats'></td>
      </tr>
    </table>
  </details>
</h3>

## Установка FreezGram

- Windows x64 — [сборки ветки dev](https://github.com/cneqq/FreezGram-PC/actions/workflows/win.yml). Скачайте артефакт **FreezGram x64 Ninja Multi-Config Debug** и распакуйте архив целиком.
- macOS — [сборки для Apple silicon](https://github.com/cneqq/FreezGram-PC/actions/workflows/mac.yml).
- Версионные сборки — [релизы FreezGram-PC](https://github.com/cneqq/FreezGram-PC/releases).

Инструкции по сборке из исходников для [Windows](docs/building-win.md), [macOS](docs/building-mac.md) и [Linux](docs/building-linux.md).

## Пакеты исходного проекта AyuGram

Команды и ссылки ниже относятся к исходному проекту AyuGram.

### Windows

#### Официальная версия

Вы можете скачать готовый бинарный файл со вкладки [Releases](https://github.com/Bush2021/ayugram/releases).

#### Winget

```bash
winget install RadolynLabs.AyuGramDesktop
```

#### Scoop

```bash
scoop bucket add extras
scoop install ayugram
```

#### Сборка вручную

См. [инструкции исходного проекта](https://github.com/Bush2021/ayugram/blob/dev/docs/building-win.md).

### macOS

#### Официальная версия

Вы можете скачать подписанный пакет со вкладки [Releases](https://github.com/Bush2021/ayugram/releases).

#### Homebrew

```bash
brew install --cask ayugram
```

### Arch Linux

#### Из исходников (рекомендованный способ)

Установите `ayugram-desktop` из [AUR](https://aur.archlinux.org/packages/ayugram-desktop).

#### Готовые бинарники

Установите `ayugram-desktop-bin` из [AUR](https://aur.archlinux.org/packages/ayugram-desktop-bin).

Примечание: данный пакет собирается не нами.

### NixOS

#### Флейк (рекомендуется)

Установите `ayugram-desktop` из [ndfined-crp/ayugram-desktop](https://github.com/ndfined-crp/ayugram-desktop)

#### Nixpkgs

Установите `ayugram-desktop` из [nixpkgs](https://search.nixos.org/packages?channel=unstable&show=ayugram-desktop)

### ALT Linux

[Sisyphus](https://packages.altlinux.org/en/sisyphus/srpms/ayugram-desktop/)

### Gentoo Linux

Инструкцию по установке можно найти в [этом репозитории](https://codeberg.org/OverLessArtem/ayugram-ebuild-gentoo).

### Void Linux
Инструкцию по установке можно найти в [этом репозитории](https://codeberg.org/OverLessArtem/ayugram-template-void)

### EPM

`epm play ayugram`

### Fedora

Из репозитория [RPM Fusion](https://admin.rpmfusion.org/pkgdb/package/free/ayugram-desktop/).

```bash
dnf install ayugram-desktop
```

### Любой другой Линукс дистрибутив

Flatpak: https://github.com/0FL01/AyuGramDesktop-flatpak

Или следуйте [официальному руководству](https://github.com/Bush2021/ayugram/blob/dev/docs/building-linux.md).

## Пожертвования

Поддержать исходный проект **AyuGram** можно на его странице пожертвований.

[Здесь доступные варианты.](https://docs.ayugram.one/donate/)

## Использованные материалы

### Телеграм клиенты

- [Telegram Desktop](https://github.com/telegramdesktop/tdesktop)
- [Kotatogram](https://github.com/kotatogram/kotatogram-desktop)
- [64Gram](https://github.com/TDesktop-x64/tdesktop)
- [Forkgram](https://github.com/forkgram/tdesktop)

### Использованные библиотеки

- [JSON for Modern C++](https://github.com/nlohmann/json)
- [SQLite](https://github.com/sqlite/sqlite)
- [sqlite_orm](https://github.com/fnc12/sqlite_orm)

### Иконки

- [Solar Icon Set](https://www.figma.com/community/file/1166831539721848736)

### Боты

- [TelegramDB](https://t.me/tgdatabase) для получения юзернейма по ID (до закрытия бесплатной версии 2 апреля 2026)
