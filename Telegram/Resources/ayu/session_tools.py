import asyncio
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import tkinter as tk
import zipfile
from contextlib import closing
from pathlib import Path, PureWindowsPath
from tkinter import filedialog, messagebox, simpledialog, ttk
from uuid import uuid4


class SessionError(Exception):
    pass


def session_database(source):
    if not source.is_file():
        raise SessionError("Файл сессии не найден.")
    return closing(sqlite3.connect(source.resolve().as_uri() + "?mode=ro", uri=True))


def validate_session_database(db):
    fields = {row[1] for row in db.execute("PRAGMA table_info(sessions)")}
    if not {"dc_id", "server_address", "port", "auth_key"} <= fields:
        raise SessionError("Это не база сессии Telethon.")


def copy_database(source, output):
    with session_database(source) as db:
        validate_session_database(db)
        with closing(sqlite3.connect(output)) as backup:
            db.backup(backup)


def tdata_members(archive):
    members = archive.infolist()
    if len(members) > 4096 or sum(item.file_size for item in members) > 256 * 1024**2:
        raise SessionError("Архив превышает лимит распаковки.")
    entries = []
    folders = set()
    for item in members:
        pieces = tuple(item.filename.rstrip("/").split("/"))
        if any(
            not piece or piece in {".", ".."} or any(char in piece for char in "\\:")
            or piece.endswith((" ", ".")) or PureWindowsPath(piece).is_reserved()
            for piece in pieces
        ):
            raise SessionError("В архиве есть недопустимый путь.")
        if not item.is_dir() and pieces[-1] in {"key_datas", "key_data"}:
            folders.add(pieces[:-1])
        entries.append((item, pieces))
    if len(folders) != 1:
        raise SessionError("В архиве должна быть одна папка tdata.")
    return entries, folders.pop()


def describe_session(source):
    if not source.is_file():
        raise SessionError("Файл сессии не найден.")
    if source.suffix.lower() == ".session":
        with session_database(source) as db:
            validate_session_database(db)
            centers = sorted({row[0] for row in db.execute(
                "SELECT dc_id FROM sessions WHERE typeof(dc_id) = 'integer'"
            )})
        return "Формат: Telethon" + (" · Дата-центр: " + ", ".join(map(str, centers)) if centers else "")
    if source.suffix.lower() != ".zip":
        raise SessionError("Выберите .session или ZIP с tdata.")
    with zipfile.ZipFile(source) as archive:
        _, folder = tdata_members(archive)
    return "Формат: ZIP с tdata · Папка: " + ("/".join(folder) or "корень архива")


def unpack_tdata(source, target):
    with zipfile.ZipFile(source) as archive:
        entries, folder = tdata_members(archive)
        for item, pieces in entries:
            output = target.joinpath(*pieces)
            if item.is_dir():
                output.mkdir(parents=True, exist_ok=True)
            else:
                output.parent.mkdir(parents=True, exist_ok=True)
                with archive.open(item) as data, output.open("xb") as file:
                    shutil.copyfileobj(data, file)
    return target.joinpath(*folder)


def set_explorer_actions(directory, executable, enabled):
    import winreg

    args = [sys.executable, "-I", "-B", str(Path(__file__).resolve()),
            str(directory), executable, "quick"]
    command = subprocess.list2cmdline(args) + ' "%1"'
    for extension in (".session", ".zip"):
        key = rf"Software\Classes\SystemFileAssociations\{extension}\shell\FreezGram.OpenSession"
        if enabled:
            with winreg.CreateKey(winreg.HKEY_CURRENT_USER, key) as action:
                winreg.SetValueEx(action, "MUIVerb", 0, winreg.REG_SZ, "Открыть аккаунт в FreezGram")
                winreg.SetValueEx(action, "Icon", 0, winreg.REG_SZ, executable)
                with winreg.CreateKey(action, "command") as handler:
                    winreg.SetValueEx(handler, "", 0, winreg.REG_SZ, command)
        else:
            for subkey in (key + "\\command", key):
                try:
                    winreg.DeleteKey(winreg.HKEY_CURRENT_USER, subkey)
                except FileNotFoundError:
                    pass


def save_result(source, directory, extension):
    result = directory / (uuid4().hex + extension)
    source.rename(result)
    return result.name


async def request(awaitable):
    return await asyncio.wait_for(awaitable, timeout=30)


class SessionTools:
    def __init__(self, root, directory, dependencies, executable, mode="", source=None):
        self.root = root
        self.directory = directory
        self.executable = executable
        self.api, self.current_session, self.desktop, self.client, self.password_required, self.conversion_error = dependencies
        self.loop = asyncio.new_event_loop()
        self.task = None
        self.buttons = []
        self.status = tk.StringVar(value=str(directory))
        self.saved = None
        self.source = source
        self.selected = tk.StringVar(value=source.name if source else "Файл не выбран")

        frame = ttk.Frame(root, padding=16)
        frame.grid(sticky="nsew")
        frame.columnconfigure(0, weight=1)
        if mode == "quick":
            ttk.Label(frame, textvariable=self.selected, wraplength=480).grid(sticky="w")
            actions = (
                ("Выбрать файл…", self.select_quick_file),
                ("Открыть аккаунт в FreezGram", self.open_quick_account),
                ("Посмотреть сведения о сессии", self.inspect_quick),
                ("Проверить, кому принадлежит сессия", self.check_quick),
                ("Сохранить сессию в папку…", self.copy_quick),
            )
            if sys.platform == "win32" and executable and "__file__" in globals():
                actions += (
                    ("Добавить быстрые действия в Проводник", self.enable_explorer),
                    ("Убрать быстрые действия из Проводника", self.disable_explorer),
                )
        else:
            ttk.Label(frame, text="Сохранённые аккаунты").grid(sticky="w")
            self.saved = ttk.Combobox(frame, state="readonly", width=52)
            self.saved.grid(sticky="ew", pady=(4, 2))
            self.refresh_accounts()
            actions = (
                ("Открыть аккаунт в FreezGram", self.open_saved),
                ("Проверить сессию", self.check),
                ("Telethon .session → tdata.zip", self.convert_to_tdata),
                ("tdata.zip → Telethon .session", self.convert_to_session),
                ("Создать и сохранить сессию ТГ", self.create),
            )
        for label, action in actions:
            button = ttk.Button(frame, text=label, command=lambda action=action: self.start(action))
            button.grid(sticky="ew", pady=3)
            self.buttons.append(button)
            if mode == "accounts" and action == self.open_saved:
                button.focus_set()
        ttk.Label(frame, textvariable=self.status, wraplength=480).grid(sticky="w", pady=(12, 0))

        root.title("Инструменты сессий — FreezGram")
        root.columnconfigure(0, weight=1)
        root.protocol("WM_DELETE_WINDOW", self.close)

    def start(self, action):
        for button in self.buttons:
            button.configure(state="disabled")
        self.status.set("Выполняется…")
        self.task = self.loop.create_task(action())
        self.root.after(0, self.poll)

    def poll(self):
        self.loop.call_soon(self.loop.stop)
        self.loop.run_forever()
        if not self.task.done():
            self.root.after(25, self.poll)
            return
        try:
            self.status.set(self.task.result() or str(self.directory))
        except SessionError as error:
            self.status.set(str(error))
        except (OSError, sqlite3.Error, zipfile.BadZipFile):
            self.status.set("Не удалось прочитать или сохранить файл. Проверьте формат и доступ к папке.")
        except asyncio.TimeoutError:
            self.status.set("Telegram не ответил вовремя.")
        except (Exception, self.conversion_error) as error:
            self.status.set(f"Операция завершилась ошибкой ({type(error).__name__}).")
        self.task = None
        if self.saved is not None:
            self.refresh_accounts()
        for button in self.buttons:
            button.configure(state="normal")

    def close(self):
        if self.task is None:
            self.loop.close()
            self.root.destroy()

    def choose(self, extension):
        path = filedialog.askopenfilename(
            parent=self.root, initialdir=self.directory, filetypes=[(extension, "*" + extension)]
        )
        return Path(path) if path else None

    def ask(self, title, label, secret=False):
        return simpledialog.askstring(title, label, parent=self.root, show="*" if secret else "")

    def ask_api(self):
        identifier = simpledialog.askinteger("Telegram API", "API ID", parent=self.root, minvalue=1)
        if identifier is None:
            return None
        key = self.ask("Telegram API", "API hash с my.telegram.org", secret=True)
        if key is None:
            return None
        if not re.fullmatch(r"[a-fA-F0-9]{32}", key.strip()):
            raise SessionError("Проверьте API hash.")
        return self.api(api_id=identifier, api_hash=key.strip())

    def workdir(self):
        return tempfile.TemporaryDirectory(prefix=".work-", dir=self.directory)

    def open_client(self, database, api):
        return self.client(
            str(database), api=api, timeout=8, connection_retries=1,
            request_retries=1, auto_reconnect=False, receive_updates=False,
        )

    async def close_client(self, client):
        if client.is_connected():
            await request(client.disconnect())
        else:
            client.session.close()

    async def desktop_session(self, source, output):
        target = output.parent / "unpacked"
        folder = unpack_tdata(source, target)
        passcode = self.ask("Пароль tdata", "Введите локальный пароль tdata или оставьте поле пустым.", secret=True)
        if passcode is None:
            return False
        desktop = self.desktop(str(folder), passcode=passcode)
        if not desktop.isLoaded() or not desktop.accountsCount:
            raise SessionError("Не удалось прочитать tdata. Проверьте локальный пароль и архив.")
        account = desktop.mainAccount
        if desktop.accountsCount > 1:
            accounts = desktop.accounts
            labels = "\n".join(f"{index}. ID {entry.UserId}" for index, entry in enumerate(accounts, 1))
            index = simpledialog.askinteger(
                "Аккаунт tdata", "Выберите номер аккаунта:\n" + labels,
                parent=self.root, minvalue=1, maxvalue=len(accounts),
            )
            if index is None:
                return False
            account = accounts[index - 1]
        client = await account.ToTelethon(session=str(output), flag=self.current_session)
        try:
            client.session.save()
        finally:
            await self.close_client(client)
        return True

    def choose_session(self):
        path = filedialog.askopenfilename(
            parent=self.root, initialdir=self.directory,
            filetypes=[("Сессии ТГ", "*.session *.zip")],
        )
        return Path(path) if path else None

    async def check(self, source=None):
        source = source or self.choose_session()
        if source is None:
            return None
        api = self.ask_api()
        if api is None:
            return None
        with self.workdir() as work:
            database = Path(work) / "check.session"
            if source.suffix.lower() == ".zip":
                if not await self.desktop_session(source, database):
                    return None
            else:
                copy_database(source, database)
            client = self.open_client(database, api)
            try:
                await request(client.connect())
                user = await request(client.get_me())
                if user is None:
                    return "Telegram не подтвердил авторизацию."
                name = " ".join(filter(None, (user.first_name, user.last_name)))
                return f"Сессия подтверждена Telegram. {name} · ID {user.id}"
            finally:
                await self.close_client(client)

    async def convert_to_session(self):
        source = self.choose(".zip")
        if source is None:
            return None
        with self.workdir() as work:
            output = Path(work) / "converted.session"
            if not await self.desktop_session(source, output):
                return None
            return "Сохранено в sessions: " + save_result(output, self.directory, ".session")

    def refresh_accounts(self):
        selected = self.saved.get()
        names = {
            path.name for path in self.directory.iterdir()
            if path.is_file() and path.suffix.lower() in {".session", ".zip"}
        }
        profiles = self.directory / ".profiles"
        if profiles.is_dir():
            names.update(
                path.name for path in profiles.iterdir()
                if path.is_dir() and (path / "tdata").is_dir()
            )
        choices = sorted(names, key=str.casefold)
        self.saved["values"] = choices
        self.saved.set(selected if selected in names else next(iter(choices), ""))

    async def export_desktop(self, source, temporary):
        api = self.ask_api()
        if api is None:
            return False
        database = temporary / "input.session"
        copy_database(source, database)
        client = self.open_client(database, api)
        try:
            await request(client.connect())
            if await request(client.get_me()) is None:
                raise SessionError("Telegram не подтвердил авторизацию.")
            desktop = await request(client.ToTDesktop(flag=self.current_session, api=api))
            if not desktop.SaveTData(str(temporary / "tdata")):
                raise SessionError("Не удалось создать tdata.")
        finally:
            await self.close_client(client)
        return True

    async def convert_to_tdata(self):
        source = self.choose(".session")
        if source is None:
            return None
        with self.workdir() as work:
            temporary = Path(work)
            if not await self.export_desktop(source, temporary):
                return None
            output = Path(shutil.make_archive(str(temporary / "converted"), "zip", temporary, "tdata"))
            return "Сохранено в sessions: " + save_result(output, self.directory, ".zip")

    async def open_saved(self):
        name = self.saved.get()
        if not name or Path(name).name != name or name in {".", ".."}:
            raise SessionError("Выберите сохранённый аккаунт.")
        return await self.open_profile(name, self.directory / name)

    async def open_profile(self, name, source):
        if not self.executable:
            raise SessionError("Откройте помощник из FreezGram.")
        profile = self.directory / ".profiles" / name
        if not (profile / "tdata").is_dir():
            with self.workdir() as work:
                temporary = Path(work)
                if source.suffix.lower() == ".zip":
                    extracted = unpack_tdata(source, temporary / "unpacked")
                    passcode = self.ask(
                        "Пароль tdata",
                        "Введите локальный пароль tdata или оставьте поле пустым.",
                        secret=True,
                    )
                    if passcode is None:
                        return None
                    desktop = self.desktop(str(extracted), passcode=passcode)
                    if not desktop.isLoaded() or not desktop.accountsCount:
                        raise SessionError("Не удалось прочитать tdata. Проверьте пароль и архив.")
                    if not desktop.SaveTData(str(temporary / "tdata")):
                        raise SessionError("Не удалось создать профиль FreezGram.")
                elif not await self.export_desktop(source, temporary):
                    return None
                staged_profile = temporary / "profile"
                staged_profile.mkdir()
                (temporary / "tdata").rename(staged_profile / "tdata")
                profile.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
                try:
                    staged_profile.rename(profile)
                except OSError:
                    if not (profile / "tdata").is_dir():
                        raise
        subprocess.Popen(
            [self.executable, "-workdir", str(profile), "-noupdate"],
            cwd=profile,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        return f"Открыт профиль FreezGram: {name}"

    def quick_source(self):
        if self.source is None:
            raise SessionError("Сначала выберите файл сессии.")
        return self.source

    async def select_quick_file(self):
        source = self.choose_session()
        if source is not None:
            description = describe_session(source)
            self.source = source
            self.selected.set(source.name)
            return description
        return None

    async def inspect_quick(self):
        return describe_session(self.quick_source())

    async def check_quick(self):
        return await self.check(self.quick_source())

    async def open_quick_account(self):
        source = self.quick_source()
        if source.parent == self.directory:
            return await self.open_profile(source.name, source)
        name = f"{source.stem[:48]}-{uuid4().hex[:8]}"
        return await self.open_profile(name, source)

    async def copy_quick(self):
        source = self.quick_source()
        describe_session(source)
        selected = filedialog.askdirectory(parent=self.root, initialdir=self.directory)
        if not selected:
            return None
        destination = Path(selected) / source.name
        with self.workdir() as work:
            staged = source
            if source.suffix.lower() == ".session":
                staged = Path(work) / "copy.session"
                copy_database(source, staged)
            try:
                output = destination.open("xb")
            except FileExistsError:
                raise SessionError("Файл с таким именем уже есть в выбранной папке.")
            try:
                with output, staged.open("rb") as file:
                    shutil.copyfileobj(file, output)
            except OSError:
                destination.unlink(missing_ok=True)
                raise
        return "Сессия сохранена: " + str(destination)

    async def enable_explorer(self):
        set_explorer_actions(self.directory, self.executable, True)
        return "Быстрые действия добавлены в меню Проводника."

    async def disable_explorer(self):
        set_explorer_actions(self.directory, self.executable, False)
        return "Быстрые действия убраны из Проводника."

    async def create(self):
        api = self.ask_api()
        if api is None:
            return None
        phone = self.ask("Вход в Telegram", "Номер телефона в международном формате")
        if not phone:
            return None
        with self.workdir() as work:
            database = Path(work) / "new.session"
            client = self.open_client(database, api)
            try:
                await request(client.connect())
                sent = await request(client.send_code_request(phone.strip()))
                code = self.ask("Вход в Telegram", "Код из Telegram", secret=True)
                if not code:
                    return None
                try:
                    await request(client.sign_in(
                        phone.strip(), code.strip(), phone_code_hash=sent.phone_code_hash,
                    ))
                except self.password_required:
                    password = self.ask("Вход в Telegram", "Облачный пароль", secret=True)
                    if not password:
                        return None
                    await request(client.sign_in(password=password))
                if await request(client.get_me()) is None:
                    raise SessionError("Telegram не подтвердил вход.")
                client.session.save()
            finally:
                await self.close_client(client)
            return "Сохранено в sessions: " + save_result(database, self.directory, ".session")


def main():
    directory = Path(sys.argv[1]).resolve()
    executable = sys.argv[2] if len(sys.argv) > 2 else None
    mode = sys.argv[3] if len(sys.argv) > 3 else ""
    source = Path(sys.argv[4]).resolve() if mode == "quick" and len(sys.argv) > 4 else None
    root = tk.Tk()
    root.withdraw()
    try:
        if source is not None:
            describe_session(source)
    except (SessionError, OSError, sqlite3.Error, zipfile.BadZipFile) as error:
        messagebox.showerror(
            "Инструменты сессий",
            str(error) if isinstance(error, SessionError) else "Не удалось прочитать файл сессии.",
            parent=root,
        )
        root.destroy()
        return
    try:
        from opentele.api import APIData, UseCurrentSession
        from opentele.exception import OpenTeleException
        from opentele.td import TDesktop
        from opentele.tl import TelegramClient
        from telethon.errors import SessionPasswordNeededError
    except ImportError:
        messagebox.showerror(
            "Инструменты сессий",
            "Проверьте папку session-tools рядом с FreezGram.exe."
            if sys.platform == "win32" else
            "Для этого Python установите opentele==1.15.1 и Telethon==1.36.0.",
            parent=root,
        )
        root.destroy()
        return
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    SessionTools(root, directory, (
        APIData, UseCurrentSession, TDesktop, TelegramClient,
        SessionPasswordNeededError, OpenTeleException,
    ), executable, mode, source)
    root.deiconify()
    root.mainloop()


if __name__ == "__main__":
    main()
