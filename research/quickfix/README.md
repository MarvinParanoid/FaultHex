# QuickFIX cross-platform research kit

Исследовательский комплект QF-Preflight. Он содержит patch stack для pinned QuickFIX и standalone regression tests к
нему.

Комплект **не подключён** к сборке FaultHex: корневой `CMakeLists.txt` его не видит, pin в
`cmake/FaultHexDependencies.cmake` не меняется. Комплект нужен для независимой проверки на Linux и Windows; он не
зависит ни от каких файлов вне `research/quickfix/`, из сети берутся только исходники QuickFIX и FaultHex.

| Документ | Содержание |
|---|---|
| `docs/defect_registry.md` | единый реестр дефектов QF-01…QF-12, соответствие старых и новых ID, состояние QF-02 (vptr) |
| `docs/patch_review.md` | ревью каждого патча: причина, побочные эффекты, lifetime, shutdown, API, критерии удаления |
| `docs/integration_proposal.md` | предложение по постоянной интеграции в FaultHex (не реализовано) |
| `docs/results_windows.md` | фактические результаты Windows-прогонов |
| `docs/linux_verification.md` | фактические результаты Linux verification: матрица A/B/C, санитайзеры, QF-06, различия Windows/Linux, выводы по патчам, условия интеграции |
| `docs/qf_linux_preflight_report.md` | итоговый отчёт этапа QF-Preflight и вердикты (с учётом Linux verification) |
| `docs/linux_agent_prompt.md` | задание для независимого Linux-прогона (выполнено, результат в `docs/linux_verification.md`) |
| `report/REPORT_TEMPLATE.md` | шаблон отчёта Linux-прогона |

## 1. Upstream revision

| | |
|---|---|
| Репозиторий | `https://github.com/quickfix/quickfix.git` |
| Commit | `2ce8a60667d95a55cdc57a210f165e19cb757126` (tag `v1.16.0`) |
| Архив | `https://codeload.github.com/quickfix/quickfix/tar.gz/2ce8a60667d95a55cdc57a210f165e19cb757126` |
| SHA-256 архива | `b912d0d387920049144c58916c3e0ab7ca51290fd1bf96e20ed0b707005a5777` |

Это тот же pin и та же сумма, что в `cmake/FaultHexDependencies.cmake`. Все значения записаны в `MANIFEST.txt`,
скрипты читают их только оттуда.

## 2. Патчи и порядок применения

Порядок задаётся файлом `patches/series`, его SHA-256 записан в `MANIFEST.txt`. Суммы патчей лежат в
`patches/SHA256SUMS`.

| # | Файл | Дефект | Суть |
|---|---|---|---|
| 0001 | `0001-acceptor-onstop-after-thread-join.patch` | QF-01a, QF-07 | `Acceptor::stop` вызывает `onStop()` после `thread_join`, а не до. Текст upstream PR #740 без изменений, одна строка. Убирает use-after-free `m_pServer` в `SocketAcceptor` и утечку listener-а `ThreadedSocketAcceptor` при раннем stop |
| 0002 | `0002-socket-accept-address.patch` | QF-03 | Настройка сессии `SocketAcceptAddress`: IPv4-литерал, на котором слушает acceptor. Неверное, пустое, неподдерживаемое (SSL-acceptor-ы) или конфликтующее на одном порту значение даёт `ConfigError` до создания сокетов. Без настройки поведение прежнее (`INADDR_ANY`) |
| 0003 | `0003-create-acceptor-close-on-failure.patch` | QF-04, QF-06 | `socket_createAcceptor` закрывает сокет при ошибке `bind`/`listen` и сохраняет код ошибки. На Windows при `SocketReuseAddress=N` ставит `SO_EXCLUSIVEADDRUSE` |
| 0004 | `0004-release-listeners-on-failed-initialize.patch` | QF-04, QF-07 | Оба acceptor-а освобождают listener-ы, созданные до неудачи в `onInitialize`, в том числе при исключениях; повторный `start()` работает. В `ThreadedSocketAcceptor` listener закрывает тот, кто снял его из `m_threads` |
| 0005 | `0005-socket-server-close-drops-from-monitor.patch` | QF-05 | `SocketServer::close` снимает listener-ы через `SocketMonitor::drop`, поэтому `~SocketMonitor` не закрывает их второй раз |
| 0006 | `0006-createpair-loopback.patch` | QF-03 | Только Windows: временный listener сигнальной пары `SocketMonitor` слушает `127.0.0.1`, а не `INADDR_ANY` |

Варианты для сравнения:

| Вариант | Состав |
|---|---|
| A | pinned без изменений |
| B | 0001 |
| C | 0001-0006 |

SHA-256 итоговых деревьев: `tree.A/B/C.sha256` в `MANIFEST.txt`. Каталог `src/python3` в сумму не входит: в git там
только symlink-и, `tar` разворачивает их на Linux и Windows по-разному.

Патчи не трогают:

- QF-02a и QF-02b: нарушения типов, которые находит UBSan vptr;
- QF-01b, QF-01c, QF-01d: гонки TSan в `Mutex` и `SessionState`.

Эти дефекты открыты, см. `docs/defect_registry.md`.

## 3. Как применяются патчи

`scripts/prepare_sources.sh <A|B|C>` выполняет шаги по порядку:

1. Скачивает архив и проверяет его SHA-256 (`verify_pin.sh`). Готовый архив можно передать через
   `QFP_QUICKFIX_ARCHIVE=<файл>`, сумма проверяется так же.
2. Распаковывает архив в `work/src/<вариант>/quickfix-src`. Имя `quickfix-src` выбрано так, чтобы ignorelist
   FaultHex `src:*quickfix-src/*` действовал так же, как при обычной сборке FaultHex.
3. Делает дерево отдельным git-репозиторием, чтобы `git apply` не вычислял пути относительно внешнего репозитория.
4. Проверяет суммы `series` и патчей. Каталог `patches/` не должен содержать файлов, которых нет в `series`.
5. Применяет патчи по порядку: `git apply --check`, затем `git apply`, коммит на каждый патч.
6. Сверяет сумму дерева с `MANIFEST.txt`.

Ошибка на любом шаге останавливает сборку. Ниже - проверенные на Windows (Git Bash) случаи и ответ скрипта:

| Случай | Ответ скрипта |
|---|---|
| изменённый патч | `patch checksum mismatch` |
| лишний патч в каталоге | `patches/ and patches/series disagree` |
| изменённый порядок в `series` | `patches/series differs from MANIFEST.txt` |
| повторное применение к уже патченому дереву | `does not apply` |

Применение вручную, без скриптов, к чистому checkout:

```sh
git clone https://github.com/quickfix/quickfix.git && cd quickfix
git checkout 2ce8a60667d95a55cdc57a210f165e19cb757126
for p in $(cat ../research/quickfix/patches/series); do git apply --check "../research/quickfix/patches/$p" && git apply "../research/quickfix/patches/$p"; done
```

(пути поправить под расположение клона). На Windows клон делать с `-c core.autocrlf=false`.

`verify_pin.sh --git` дополнительно клонирует QuickFIX на pinned-коммите и сравнивает его с архивом
(`diff -r --no-dereference`).

## 4. Тесты

`tests/` - отдельный CMake-проект (C++23), он собирается на Linux (GCC, Clang) и Windows (MSVC).

| Файл | Назначение |
|---|---|
| `tests/src/qf_preflight.cpp` | сценарии; один процесс на сценарий |
| `tests/src/platform_{linux,win}.cpp` | listener-ы процесса (`/proc/net/tcp*` + `/proc/self/fd`; `GetExtendedTcpTable`), TIME_WAIT, число fd/handle-ов и потоков |
| `tests/src/hooks_linux.cpp` | `-Wl,--wrap=bind,socket,close`: bind на `INADDR_ANY` переписывается на 127.0.0.1, bind на не-loopback адрес отклоняется, учитываются сокеты и `EBADF` |
| `tests/src/hooks_win.cpp` | то же через подмену import-слотов `bind`/`socket`/`closesocket`/`CreateThread` |
| `tests/plan.txt` | 35 шагов `<socket\|threaded> <команда> [аргументы]` |

Команды плана:

| Команда | Что проверяет | Дефект |
|---|---|---|
| `repro_qf01a 3000` | stop `SocketAcceptor`, пока поток acceptor-а ещё в `onStart` | QF-01a |
| `repro_qf07 500 0`, `repro_qf07 20 300` | ранний stop `ThreadedSocketAcceptor`; второй - только Windows (задержка старта потока), на Linux `N/A` | QF-07 |
| `repro_qf03` | какие адреса QuickFIX запрашивает у bind; захват порта через `SO_REUSEADDR`; два acceptor-а с reuse по умолчанию (INFO) | QF-03, QF-08 |
| `config_validation` | 11 значений `SocketAcceptAddress`: допустимые и недопустимые | QF-03 |
| `r1_repeat 20` | 20 циклов logon, ордер, stop; повторный start того же объекта | lifecycle |
| `r2_stop_active 0/1` | stop при активной сессии | lifecycle |
| `r3_stop_early 200` | stop сразу после start, во время старта и выхода потока | QF-01a, QF-07 |
| `r5_rebind` | bind того же порта после stop; reuse N - INFO с числом TIME_WAIT | lifecycle |
| `r6_loopback` | listener только на 127.0.0.1, недоступен по внешним адресам хоста | QF-03 |
| `r7_second_bind` | второй acceptor на занятом порту: отказ, в исключении код `EADDRINUSE` (Linux) или `WSAEADDRINUSE` (Windows), ни одного оставшегося сокета | QF-04, QF-06 |
| `r8_resend`, `r9_filestore` | resend, восстановление из FileStore после перезапуска | регрессия |
| `partial_init`, `partial_init_exception` | неудачный start из-за занятого порта (код `EADDRINUSE`/`WSAEADDRINUSE`) или неверной настройки; повторный start | QF-04, QF-06 |
| `client_disconnect` | соединение без logon, мусор, logon с обрывом FIN и RST, затем нормальная сессия | lifecycle |
| `resource_stability 20` | fd/handle-ы, потоки, listener-ы, сокеты до и после 20 циклов; TIME_WAIT отдельно | ресурсы |
| `vptr_probe` | путь `Session::persist` и `FIX44::Message::getHeader` для UBSan vptr | QF-02a, QF-02b |
| `double_close 5` | close уже закрытого дескриптора при остановке | QF-05 |

Каждая проверка печатает одну строку: `PASS`, `FAIL`, `N/A` (с причиной) или `INFO`. Все сценарии ограничены по
времени и используют только loopback и собственные процессы.

QF-06 проверяют `r7.rejection_reports_address_in_use` и `pi.failure_reports_address_in_use`. Они требуют именно тот
код, с которым упал `bind()`: `EADDRINUSE` на Linux, `WSAEADDRINUSE` на Windows (`ErrorAddressInUse()` и
`SocketErrorTag()` в `platform_*.cpp`). До 2026-12-22 эти проверки назывались `*_reports_socket_error` и требовали
только ненулевой код. На Linux этого мало: `socket_close()` на пути ошибки вызывает `shutdown()`, и код
подменяется на `ENOTCONN`, оставаясь ненулевым. `scripts/qf06_mutation.sh` показывает, что новые проверки такую
подмену находят (раздел 5).

## 5. Сборка и запуск на Linux

Пакеты (Arch):

```sh
sudo pacman -S --needed base-devel gcc clang compiler-rt llvm cmake ninja git python curl util-linux iproute2 procps-ng openssl
```

Минимальные версии: GCC 14, Clang 19, CMake 3.25. Для Ubuntu 24.04 (как в CI FaultHex): `gcc-14 g++-14 clang-19
libclang-rt-19-dev cmake ninja-build git python3 curl`. Имена `gcc`, `g++`, `clang`, `clang++` должны указывать на эти
версии. Комплект проверен на Arch с GCC 16.2.1, Clang 23.1.7, CMake 4.5.2, glibc 2.44
(`docs/linux_verification.md`).

Полный прогон, из корня клона FaultHex:

```sh
cd research/quickfix
chmod +x scripts/*.sh scripts/*.py
QFP_NETNS=1 scripts/run_all.sh --with-ssl
QFP_NETNS=1 scripts/qf06_mutation.sh
```

Так выполнялась Linux verification. `QFP_NETNS=1` запускает каждый шаг в отдельном network namespace (только
loopback); шаг `r6.not_reachable_on_host_address` в нём получает `N/A`. Готовый архив QuickFIX можно передать через
`QFP_QUICKFIX_ARCHIVE=<файл>`, сумма проверяется по `MANIFEST.txt`.

`run_all.sh` проверяет совместимость с FaultHex дважды: на релизном коммите из манифеста (варианты A и C) и на
`origin/main` (вариант C).

Рабочий каталог - `research/quickfix/work` (в `.gitignore`) или `$QFP_WORK`. Пошагово:

```sh
scripts/collect_env.sh
scripts/scan_package.sh
scripts/verify_pin.sh --git
for v in A B C; do scripts/prepare_sources.sh "$v" --force; done
scripts/build_matrix.sh                                   # 3 варианта x 5 конфигураций
scripts/build_matrix.sh --variants C --configs gcc-ssl-compile
scripts/run_matrix.sh
scripts/qf06_mutation.sh                                  # QF-06: тест находит подмену кода ошибки
python3 scripts/classify.py work/results/runs > work/results/sanitizers-harness.md
scripts/faulthex_compat.sh                                # FaultHex v0.1.0-alpha.1, варианты A и C
scripts/faulthex_compat.sh --ref origin/main --variants C # текущий main
python3 scripts/classify.py work/results/faulthex > work/results/sanitizers-faulthex.md  # по подкаталогам <commit12>
```

Конфигурации `build_matrix.sh`:

| Конфигурация | Компилятор, тип | Санитайзеры |
|---|---|---|
| `gcc-release` | GCC, Release | нет |
| `clang-release` | Clang, Release | нет |
| `clang-asan-ubsan` | Clang, Debug | `address,undefined,vptr`, `-fno-sanitize-recover=undefined`, **без** ignorelist (gate) |
| `clang-ubsan-collect` | Clang, Debug | те же, с recover: собирает все отчёты (диагностика) |
| `clang-tsan` | Clang, RelWithDebInfo | `thread`, отдельная сборка |
| `gcc-ssl-compile` | GCC, Release | нет; только компиляция QuickFIX с `HAVE_SSL=ON` |

Флаги применяются ко всем целям, включая QuickFIX. Suppression-файлы не используются.

Clang 23 больше не включает `vptr` в группу `undefined`. Поэтому `vptr` указан явно и при компиляции, и при линковке
(иначе линковка не находит `__ubsan_vptr_type_cache`). По той же причине `-fno-sanitize-recover=undefined` не делает
`vptr` невосстановимым: останов gate на первом отчёте vptr обеспечивает `UBSAN_OPTIONS=halt_on_error=1`, который
`run_matrix.sh` задаёт для `clang-asan-ubsan`.

Для каждой сборки фактические флаги сохраняются в `work/results/builds/<сборка>.flags.txt`, CMake cache - в
`<сборка>.CMakeCache.txt`. Сборка останавливается, если CMake выбрал компилятор не того семейства.

Переменные окружения `run_matrix.sh`:

| Переменная | Действие |
|---|---|
| `QFP_NETNS=1` | каждый шаг в `unshare -rn`, только loopback |
| `QFP_NO_ASLR=1` | `setarch -R`, если TSan не стартует из-за ASLR |
| `QFP_TIMEOUT_SEC` | базовый таймаут: 600 с, ×2 для ASan/UBSan, ×4 для TSan |

Статусы шагов: `PASS`, `FAIL`, `SANITIZER`, `TIMEOUT`, `CRASH`.

Ненулевой код возврата `run_matrix.sh` нормален: варианты A и B **должны** падать, так дефекты и воспроизводятся.
Оценивается сравнение A/B/C.

`faulthex_compat.sh` клонирует FaultHex заново, создаёт detached worktree на заданном коммите и подставляет
подготовленное дерево через `-DFETCHCONTENT_SOURCE_DIR_QUICKFIX`. Затем по presets `gcc`, `clang`,
`clang-asan-ubsan` запускаются ctest и целиком оба бинарника тестов. Дополнительно выполняются два прогона:

- `clang-asan-ubsan-noignore`: без vptr ignorelist, отвечает на вопрос, нужен ли он ещё;
- `clang-tsan`: integration-бинарник под TSan.

Ничего не коммитится и не пушится.

Результаты FaultHex лежат в `work/results/faulthex/<первые 12 символов коммита>/`. Весь архив: `work/qfp-results-<время>.tar.gz`. Шаблон отчёта: `report/REPORT_TEMPLATE.md`.

## 6. Сборка и запуск на Windows

Нужны VS 2022 (MSVC x64), CMake 3.25 или новее, Ninja, Git for Windows (bash для подготовки исходников). Клон
FaultHex делать с `core.autocrlf=false`; `research/quickfix/.gitattributes` (`* -text`) защищает патчи и при
`autocrlf=true`, иначе суммы патчей не совпадут.

```bat
rem Git Bash, из research/quickfix:
bash scripts/prepare_sources.sh C

rem x64 Native Tools Command Prompt for VS 2022, из research/quickfix:
scripts\windows\build.cmd C none
scripts\windows\build.cmd C asan
powershell -File scripts\windows\run.ps1 -Build C-msvc-none
powershell -File scripts\windows\run.ps1 -Build C-msvc-asan
```

Итоги: `work\results\runs\<сборка>\summary.txt`. Для ASan-сборки каталог `clang_rt.asan_dynamic-x86_64.dll`
(`%VCToolsInstallDir%bin\Hostx64\x64`) должен быть в `PATH`.

На Windows `verify_pin.sh --git` сообщает о 15 различиях в `src/python3`: Git for Windows без поддержки symlink
записывает их как текстовые файлы. Сами патчи и суммы деревьев от этого не зависят.

На MSVC нет UBSan и TSan. `clang-cl -fsanitize=vptr` не поддерживается для `x86_64-pc-windows-msvc`. QF-02 и TSan
проверяются только на Linux.

## 7. Ожидаемые результаты

Подтверждены прогонами на Windows (`docs/results_windows.md`) и Linux (`docs/linux_verification.md`).

| Сценарий | A (pinned) | B (+0001) | C (0001-0006) |
|---|---|---|---|
| `repro_qf01a`, `r3_stop_early` | Linux Release: SIGSEGV; Windows ASan: heap-use-after-free; Linux ASan: не виден без `max_free_fill_size` | чисто | чисто |
| `repro_qf07 500 0` | утечка почти в каждом цикле | 0 | 0 |
| `repro_qf03`, `r6_loopback`, `config_validation` | FAIL (bind на `0.0.0.0`, настройка игнорируется) | FAIL | PASS |
| `partial_init`, `partial_init_exception`, `r7_second_bind` | FAIL (остаются сокеты, повторный start невозможен); код `EADDRINUSE`/`WSAEADDRINUSE` сохраняется | FAIL | PASS |
| `double_close` | FAIL (`WSAENOTSOCK`/`EBADF`) | FAIL | PASS |
| `r1`, `r2`, `r5`, `r8`, `r9`, `client_disconnect`, `resource_stability` | PASS, кроме threaded-случаев с QF-07 | PASS | PASS |
| UBSan vptr (`clang-asan-ubsan`), Linux | QF-02a, QF-02b | QF-02a, QF-02b | QF-02a, QF-02b (патчи их не трогают) |
| TSan, Linux | QF-01b/c/d, QF-10 (threaded); QF-01a виден в TSan FaultHex | QF-01b/c/d, QF-10 | QF-01b/c/d, QF-10 |
| `qf06_mutation.sh`, Linux | - | - | C: PASS; мутант без `socket_close_keep_error`: FAIL |

Под gate `clang-asan-ubsan` шаги с сессией останавливаются на первом отчёте vptr QF-02 до проверок; их проверки под
ASan видны в `clang-ubsan-collect`.

## 8. Фактически проведённые проверки

| Проверка | Статус |
|---|---|
| Применение серии к архиву и к чистому `git checkout` pinned-коммита, совпадение деревьев с манифестом | PASS (Windows, Git Bash; Linux) |
| Fail-fast-случаи из раздела 3 | PASS (Windows, Git Bash) |
| Матрица 35 шагов, MSVC Release и ASan, A/B/C | PASS для C: 35/35, отчётов ASan нет. A и B воспроизводят дефекты (`docs/results_windows.md`) |
| `scripts/windows/build.cmd` и `run.ps1` из этой ветки, C ASan, выборка шагов | PASS |
| Linux: 16 сборок (A/B/C x 5 конфигураций, SSL-компиляция C) | PASS (после исправлений комплекта 2026-12-22) |
| Linux: матрица 35 шагов x 15 сборок | C: ни одной проверки FAIL, ни одного CRASH/TIMEOUT; A и B воспроизводят дефекты (`docs/linux_verification.md`, раздел 3) |
| Linux: ASan/LSan, UBSan vptr, TSan | отчёты отнесены по стекам: QF-02a/b, QF-01b/c/d, QF-10, LSan QF-04 в A/B, runtime деманглера; новых мест в C нет |
| Linux: усиленный QF-06, мутация | DETECTED (`qf06_mutation.sh`) |
| Linux: FaultHex `v0.1.0-alpha.1` (A и C) и `main` M0.8 (C) | PASS: 144/144 и 171/171; без ignorelist 22 теста падают из-за QF-02 |
| Windows: усиленный QF-06 | NOT TESTED |

## 9. Известные ограничения

- `classify.py` делает первичную разметку по шаблонам и на реальных Linux-логах ошибается (`Mutex.h` попадает в
  QF-01a, `SessionState::enabled` в QF-01c). Каждое отнесение к ID нужно проверить по стеку в логе.
- Перехват через `--wrap` не действует внутри разделяемых библиотек. На Linux нет задержки старта потока, поэтому
  `repro_qf07 20 300` и `r3.stop_before_acceptor_thread_runs` получают `N/A`.
- На Linux ASan по умолчанию не видит QF-01a: обход освобождённого `std::map` идёт внутри неинструментированного
  `libstdc++.so`. Дефект виден как SIGSEGV в Release и под ASan с `max_free_fill_size=4096`.
- `double_close` на Linux видит только `EBADF`. Если номер fd уже занят чужим дескриптором, повторный close
  проходит молча.
- 0001 не исправляет QF-01a, если `block()`/`poll()` работает в одном потоке, а `stop()` вызывается из другого.
  Разрушение без `stop()` (#536) не покрыто.
- 0002 поддерживает только IPv4. SSL-acceptor-ы отвергают настройку. Компиляция SSL-файлов проверена только на Linux
  (`gcc-ssl-compile`).
- `SocketInitiator` (QF-11, #799/#800) не патчился и целевым сценарием не проверялся.
- Усиленные проверки QF-06 на Windows не запускались.
