# Единый реестр дефектов QuickFIX v1.16.0 для FaultHex

Версия реестра: 2026-12-22, после Linux verification (`linux_verification.md`). Объект: QuickFIX/C++ commit `2ce8a60667d95a55cdc57a210f165e19cb757126`
(tag v1.16.0), pinned в FaultHex `v0.1.0-alpha.1` (`cmake/FaultHexDependencies.cmake`).

Правила ведения:

- ID, опубликованные в документации FaultHex, сохраняют исходный смысл: QF-01 - результаты TSan, QF-02 - нарушения
  vptr.
- Ни один ID не используется повторно для другого дефекта.
- Дефекты, которые Windows-этап нумеровал иначе, получают ID по этому реестру. Старый номер сохраняется в столбце
  «Прежний ID» и в таблице соответствия.
- Подпункты `a`, `b`, … делят дефект FaultHex на отдельные первопричины, когда у них разные исправления.

## 1. Почему разошлись ID QF-02

| Источник | Что значит QF-02 |
|---|---|
| FaultHex `docs/upstream/QF-02-quickfix-type-confusion.md`, release notes `v0.1.0-alpha.1` | Два нарушения типов, которые нашёл UBSan `vptr` (Clang 19, ubuntu-24.04): `src/C++/Session.cpp:664` и `include/quickfix/fix44/Message.h:70` |
| Windows-отчёт QF-Preflight (локальный документ, в комплект не входит) | Утечка listener-а `ThreadedSocketAcceptor` при раннем `stop()` |

Как возникло расхождение: Windows-этап нумеровал дефекты заново, начиная с QF-01. Его QF-01 по сути совпал с
подпунктом QF-01 FaultHex: use-after-free `m_pServer` в `SocketAcceptor`, TSan-отчёты `SocketAcceptor.cpp:114-117`.
Следующий номер, QF-02, получила новая находка. Документы FaultHex при этом не сверялись. Это ошибка ведения ID в
Windows-этапе, а не новое знание о дефектах.

Исправление:

- QF-02 возвращается к исходному смыслу FaultHex: vptr.
- Утечка listener-а `ThreadedSocketAcceptor` получает новый ID **QF-07**.
- Windows-QF-01 становится **QF-01a**.
- Windows-QF-03…QF-06 сохраняют свои номера: в FaultHex этих ID не было.
- Windows-отчёт не переписывается: в его начало добавлена эррата со ссылкой на этот реестр (локальный документ, в комплект не входит).

### Фактическое состояние первоначального QF-02 (vptr)

| Вопрос | Ответ | Основание |
|---|---|---|
| Исправлен ли патчами 0001-0006? | **Нет.** Ни один патч не трогает `FieldMap::getField<T>`, макрос `FIELD_GET_REF` или сгенерированные `fix4x/Message.h` | `patches/*.patch`: изменены только Acceptor, SocketAcceptor, ThreadedSocketAcceptor, SSL-acceptor-ы, SocketServer, SessionSettings.h, Utility |
| Первопричина | QF-02a: `FieldMap::getField<T>()` возвращает `*reinterpret_cast<const T *>(&getFieldRef(T::tag))` (`FieldMap.h:145`). `FieldBase` читается как `UInt64Field` и т.п. QF-02b: сгенерированный `Header& getHeader() { return (Header&)m_header; }` приводит `FIX::Header` к `FIX44::Header`, объект которого не создавался | Чтение кода pinned-дерева |
| Проверен ли на Windows? | **Нет и невозможно.** `clang-cl -fsanitize=vptr` → `unsupported option '-fsanitize=vptr' for target 'x86_64-pc-windows-msvc'`. У MSVC нет UBSan | W-Preflight, QF-Preflight |
| Что значит чистый MSVC ASan? | Ничего для QF-02. ASan не проверяет динамический тип, а UB здесь не порождает некорректный доступ к памяти: раскладки совпадают | Свойство инструмента |
| Статус | **OPEN, не исправлен.** Linux: подтверждён в A, B и C без изменений | `linux_verification.md`, раздел 5.2 |
| Что проверит Linux-пакет | `clang-asan-ubsan` (gate) и `clang-ubsan-collect` (сбор всех отчётов) без ignorelist; сценарий `vptr_probe` и все сценарии с сессией. В FaultHex: прогон `clang-asan-ubsan-noignore` | `README.md`, раздел 5 |
| Результат Linux | Gate: `Session.cpp:664` и `fix44/Message.h:70` в A, B и C. Collect: 46 мест (15 downcast, 31 member call), все внутри QuickFIX, набор одинаков в A/B/C и совпадает с FaultHex без ignorelist. FaultHex без ignorelist: 22 падающих теста на обеих ревизиях. Vptr ignorelist остаётся нужен | `linux_verification.md`, разделы 5.2 и 8 |

## 2. Таблица соответствия ID

| ID реестра | Прежний ID в FaultHex | Прежний ID в Windows-этапе | Кратко |
|---|---|---|---|
| QF-01 | QF-01 | - | Обзор TSan: 119 гонок в integration-бинарнике FaultHex, все внутри QuickFIX |
| QF-01a | QF-01 (группа `SocketAcceptor.cpp:114-117`, 13 гонок, краш) | QF-01 | Гонка и use-after-free `m_pServer` между `onStart` и `onStop` |
| QF-01b | QF-01 (группа `Mutex.h:57`, 47 гонок) | - | `FIX::Mutex::lock` читает `m_count`/`m_threadID` до захвата |
| QF-01c | QF-01 (группы `SessionState.h:102`, `FieldTypes.h:64,503`, 26+24 гонки) | - | Гонка на `UtcTimeStamp` в `SessionState` |
| QF-01d | QF-01 (группа `SessionState.h:57,60`, 9 гонок) | - | bool-флаги `SessionState` без синхронизации |
| QF-02 | QF-02 | - | Обзор: нарушения типов, UBSan vptr |
| QF-02a | QF-02 (`Session.cpp:664`) | - | `getField<T>` через `reinterpret_cast` |
| QF-02b | QF-02 (`fix44/Message.h:70`) | - | Приведение `FIX::Header` к `FIX44::Header` |
| QF-03 | - | QF-03 | Bind только на `INADDR_ANY`, в том числе временный listener WIN32 `socket_createpair` |
| QF-04 | - | QF-04 (расширен) | Сокеты, созданные до неудачной инициализации acceptor-а, не закрываются (в том числе при исключениях) |
| QF-05 | - | QF-05 | Двойной close listener-а (`SocketServer::close` и `~SocketMonitor`) |
| QF-06 | - | QF-06 | Потеря кода ошибки при закрытии сокета на пути ошибки (подход PR #800) |
| QF-07 | - | **QF-02** | Утечка listener-а `ThreadedSocketAcceptor` при раннем `stop()` |
| QF-08 | - | (наблюдение в QF-03) | `SocketReuseAddress` по умолчанию `Y`: на Windows второй listener занимает тот же порт |
| QF-09 | - | (наблюдение, 4.3) | `AllowedRemoteAddresses` проверяется после обработки Logon |
| QF-10 | - | (upstream #798) | Гонка в `ThreadedSocketConnection::disconnect` |
| QF-11 | - | (часть #799/#800) | `~SocketMonitor` не закрывает `m_connectSockets` у `SocketInitiator` |
| QF-12 | - | (upstream #536) | Разрушение acceptor-а/initiator-а без `stop()` или во время старта потока |

## 3. Реестр

Обозначения статусов:

| Статус | Значение |
|---|---|
| OPEN | дефект есть, патча нет |
| FIXED BY PATCH | патч есть, исправление подтверждено там, где указано |
| MITIGATED BY CONFIG | обходится настройкой |
| SUSPECTED | только по чтению кода |
| KNOWN UPSTREAM | есть upstream-запись, у нас не воспроизводилось |

Linux-данные в строках ниже получены Linux verification 2026-12-21/22 (`linux_verification.md`). Счётчики TSan
харнеса и FaultHex приведены там же.

### QF-01a: гонка и use-after-free `m_pServer` в `SocketAcceptor`

| Поле | Значение |
|---|---|
| Component | `Acceptor::stop`, `SocketAcceptor::onStart`/`onStop` |
| Root cause | `Acceptor::stop` вызывает `onStop()` до `thread_join`. `onStop` читает `m_pServer` и обходит его карты. Поток acceptor-а в конце `onStart` выполняет `m_pServer->close(); delete m_pServer; m_pServer = 0`. Обычный указатель без синхронизации |
| Affected platforms | Все (ошибка в общем коде). Наблюдался: Linux (FaultHex: TSan, SIGSEGV в `Acceptor::stop`), Windows (MSVC ASan heap-use-after-free) |
| Reproducer | `socket repro_qf01a 3000` (усилитель: задержка close в главном потоке); `socket r3_stop_early 200` (без усилителя) |
| Detection mechanism | ASan heap-use-after-free; TSan data race `SocketAcceptor.cpp:114-117`; краш |
| Associated patch | 0001 (PR #740 без изменений) |
| Upstream | PR #740, открыт с 2026-06-08, не влит; issue #536 смежный |
| Status | FIXED BY PATCH для `start()`/`stop()`: Windows MSVC Release и ASan; Linux: в A SIGSEGV в Release (5 из 5), в B и C нет; TSan FaultHex 42 -> 0. **Не покрыто:** `block()`/`poll()` в одном потоке и `stop()` в другом (`m_threadid == 0`, join не ждёт) |
| Pilot impact | Блокирует пилот без патча. С патчем: условие - FaultHex использует только `start()`/`stop()` (так сейчас: `BrokerEngine`, `ClientEngine`) |

### QF-01b: `FIX::Mutex::lock` читает состояние до захвата

| Поле | Значение |
|---|---|
| Component | `src/C++/Mutex.h` (рекурсивная обёртка над pthread/CRITICAL_SECTION) |
| Root cause | `lock()` сравнивает `m_threadID` и меняет `m_count` без атомарности. Чтение происходит до захвата мьютекса, отсюда data race на полях счётчика рекурсии (по описанию FaultHex QF-01; код не менялся) |
| Affected platforms | Код общий. На Windows используется ветка `CRITICAL_SECTION` - другая реализация, гонка там не проверялась (у MSVC нет TSan). Linux: FaultHex TSan, 47 отчётов |
| Reproducer | Любой сценарий с сессией под TSan (`clang-tsan` в пакете; FaultHex integration под TSan) |
| Detection mechanism | TSan |
| Associated patch | нет |
| Upstream | нет записи |
| Status | OPEN. Linux: подтверждён в A, B и C, в том же объёме (харнес и FaultHex). Патчи не затрагивают. Windows: NOT APPLICABLE (`CRITICAL_SECTION`) |
| Pilot impact | Блокирует внешний пилот по позиции FaultHex QF-01, пока не оценён upstream или не обоснован как безвредный |

### QF-01c: гонка на `UtcTimeStamp` в `SessionState`

| Поле | Значение |
|---|---|
| Component | `SessionState.h:102` (`lastSentTime`, `withinHeartBeat`), `FieldTypes.h:64,503` |
| Root cause | Время последней отправки и приёма читается и пишется из разных потоков (пользовательский `sendToTarget` и поток сессии) без блокировки |
| Affected platforms | Все (общий код). Linux: FaultHex TSan, 50 отчётов |
| Reproducer | `r1_repeat`, `r8_resend`, `client_disconnect` под TSan; FaultHex integration под TSan |
| Detection mechanism | TSan |
| Associated patch | нет |
| Upstream | нет записи |
| Status | OPEN. Linux: подтверждён в A, B и C, `lastSentTime` против `withinHeartBeat`; патчи не затрагивают |
| Pilot impact | Как QF-01b |

### QF-01d: bool-флаги `SessionState`

| Поле | Значение |
|---|---|
| Component | `SessionState.h:57,60` (`enabled`, `receivedLogon` и соседние) |
| Root cause | Неатомарные флаги читаются и пишутся из разных потоков |
| Affected platforms | Все. Linux: FaultHex TSan, 9 отчётов |
| Reproducer | Как QF-01c |
| Detection mechanism | TSan |
| Associated patch | нет |
| Upstream | нет записи |
| Status | OPEN. Linux: подтверждён в A, B и C (`enabled`, `receivedLogon`, `sentLogon`); патчи не затрагивают |
| Pilot impact | Как QF-01b |

### QF-02a: `FieldMap::getField<T>` через `reinterpret_cast`

| Поле | Значение |
|---|---|
| Component | `FieldMap.h:145`, макрос `FIELD_GET_REF`; место отчёта `Session.cpp:664` (`Session::persist`, `getField<MsgSeqNum>`) |
| Root cause | `FieldBase` в карте полей читается как типизированное поле (`UInt64Field`), которым объект не является |
| Affected platforms | Все (UB в общем коде). Обнаруживается только Clang UBSan `vptr` на Linux |
| Reproducer | `vptr_probe`, любой сценарий с отправкой сообщения при `PersistMessages=Y` |
| Detection mechanism | UBSan `-fsanitize=vptr` |
| Associated patch | нет |
| Upstream | нет записи |
| Status | OPEN. Linux: подтверждён в A, B и C; вместе с семейством 45 мест (`linux_verification.md`, 5.2). Windows: инструмента нет |
| Pilot impact | Блокирует внешний пилот (позиция FaultHex QF-02). В FaultHex подавлен ignorelist-ом только для `vptr` и только в `*quickfix-src/*` |

### QF-02b: приведение `FIX::Header` к `FIX44::Header`

| Поле | Значение |
|---|---|
| Component | сгенерированные `include/quickfix/fix4x/Message.h`, `fix5x`, `fixt11`: `Header& getHeader() { return (Header&)m_header; }` |
| Root cause | Объект создан как `FIX::Header`, используется как производный `FIX44::Header` |
| Affected platforms | Все. Обнаруживается Clang UBSan `vptr` |
| Reproducer | `vptr_probe` (`FIX44::Message::getHeader`), `client_disconnect` (сырое `FIX44::Logon`) |
| Detection mechanism | UBSan `vptr` (downcast) |
| Associated patch | нет |
| Upstream | нет записи |
| Status | OPEN. Linux: подтверждён в A, B и C |
| Pilot impact | Как QF-02a |

### QF-03: bind только на `INADDR_ANY`

| Поле | Значение |
|---|---|
| Component | `socket_createAcceptor` (`Utility.cpp`), `SocketAcceptor`, `ThreadedSocketAcceptor`, WIN32 `socket_createpair` |
| Root cause | Адрес bind зашит как `INADDR_ANY`; настройки адреса для acceptor-а нет. На WIN32 сигнальная пара каждого `SocketMonitor` создаётся через временный listener на `INADDR_ANY` |
| Affected platforms | Listener acceptor-а: все. `socket_createpair`: только Windows (на POSIX используется `socketpair(AF_UNIX)`, NOT APPLICABLE) |
| Reproducer | `repro_qf03`, `config_validation`, `r6_loopback` |
| Detection mechanism | Перехват bind в харнесе: запрошенные адреса; таблица listener-ов процесса; попытка соединения на внешний адрес хоста |
| Associated patch | 0002 (настройка `SocketAcceptAddress`, строгая проверка в `onConfigure`), 0006 (createpair на 127.0.0.1) |
| Upstream | нет записи |
| Status | FIXED BY PATCH: Windows и Linux (C: bind только 127.0.0.1, `config_validation` 12/12; A и B 1/12). `socket_createpair` на Linux NOT APPLICABLE |
| Pilot impact | Без патча acceptor FaultHex слушает все интерфейсы. Для пилота на общем стенде это блокер, если нет внешней сетевой изоляции |

### QF-04: сокеты при частичной инициализации

| Поле | Значение |
|---|---|
| Component | `socket_createAcceptor` (ошибка bind/listen), `SocketAcceptor::onInitialize`, `ThreadedSocketAcceptor::onInitialize` |
| Root cause | (1) `socket_createAcceptor` не закрывает сокет при ошибке bind/listen. (2) При ошибке на N-й сессии listener-ы 1..N-1 остаются открытыми: в `SocketAcceptor` при не-`SocketException` (например, `ConfigError` из `getInt`) `m_pServer` не освобождается; `ThreadedSocketAcceptor` ничего не закрывает. Повторный `start()` после этого падает на занятом порту |
| Affected platforms | Все |
| Reproducer | `partial_init`, `partial_init_exception`, `r7_second_bind` |
| Detection mechanism | Учёт сокетов через перехват `socket`/`close`; таблица listener-ов; повторный start |
| Associated patch | 0003 (close в `socket_createAcceptor`), 0004 (освобождение в обоих acceptor-ах, включая исключения) |
| Upstream | issue #799, PR #800 (часть про `socket_createAcceptor`) |
| Status | FIXED BY PATCH: Windows и Linux. Linux A/B: LSan-утечка `SocketServer` из `SocketAcceptor::onInitialize`; C чисто |
| Pilot impact | Низкое: проявляется при ошибке конфигурации или занятом порту. Повторный запуск в том же процессе без патча не работает |

### QF-05: двойной close listener-а

| Поле | Значение |
|---|---|
| Component | `SocketServer::close`, `~SocketMonitor` |
| Root cause | `SocketServer::close` закрывает listener-ы, но не убирает их из `SocketMonitor`. Деструктор монитора закрывает их второй раз |
| Affected platforms | Все. На Linux опаснее: номер fd переиспользуется сразу, второй close может закрыть чужой дескриптор, и тогда ошибки `EBADF` не будет |
| Reproducer | `socket double_close 5` |
| Detection mechanism | Счётчик `WSAENOTSOCK`/`EBADF` в перехвате close (не видит случай с чужим fd) |
| Associated patch | 0005 |
| Upstream | нет записи |
| Status | FIXED BY PATCH: Windows и Linux (`EBADF` за 5 циклов: A 10, B 5, C 0) |
| Pilot impact | Среднее: возможное закрытие чужого дескриптора при остановке на Linux |

### QF-06: потеря кода ошибки

| Поле | Значение |
|---|---|
| Component | путь ошибки `socket_createAcceptor` |
| Root cause | Если закрыть сокет на пути ошибки (как в PR #800), `closesocket`/`close` перезаписывает `WSAGetLastError`/`errno`. `SocketException` создаётся позже и сообщает `wsaerror[0]`/`errno[0]` |
| Affected platforms | Windows: успешный `closesocket` обнуляет код (промежуточная версия патча). Linux: подтверждено мутацией, механизм другой: `socket_close()` вызывает `shutdown()` до `close()`, и `EADDRINUSE` подменяется на `ENOTCONN` |
| Reproducer | `r7_second_bind`, `partial_init` (проверки `*_reports_address_in_use`: точный код `EADDRINUSE`/`WSAEADDRINUSE`); `scripts/qf06_mutation.sh` (Linux) |
| Detection mechanism | Текст исключения |
| Associated patch | 0003 (`socket_close_keep_error`) |
| Upstream | регрессия в PR #800 (замечание не отправлялось) |
| Status | FIXED BY PATCH: Windows и Linux; на Linux усиленный тест находит мутацию (`linux_verification.md`, раздел 7). Остаток: путь «неверный адрес» в `socket_createAcceptor` возвращает ошибку без кода; на него не попасть через acceptor-ы, потому что `onConfigure` отклоняет такую конфигурацию раньше |
| Pilot impact | Диагностика |

### QF-07 (прежний Windows-QF-02): утечка listener-а `ThreadedSocketAcceptor` при раннем `stop()`

| Поле | Значение |
|---|---|
| Component | `Acceptor::stop`, `ThreadedSocketAcceptor::onStart`/`onStop`/`socketAcceptorThread` |
| Root cause | `onStop` до `thread_join`: `onStop` очищает пустую `m_threads`, затем `onStart` запускает accept-потоки, которые сразу выходят по `isStopped()`, не закрыв listener |
| Affected platforms | Все (общий код). Windows: 496-499 из 500 циклов на pristine |
| Reproducer | `threaded repro_qf07 500 0`; `repro_qf07 20 300` (только Windows: задержка старта потока) |
| Detection mechanism | Таблица listener-ов процесса после stop |
| Associated patch | 0001 (основное), 0004 (владение закрытием, очистка после `onStop`) |
| Upstream | закрывается PR #740 (в описании PR не указано) |
| Status | FIXED BY PATCH: Windows и Linux (A: 500 из 500 в Release и ASan; B, C: 0). Под TSan не воспроизведён за 500 циклов |
| Pilot impact | FaultHex `ThreadedSocketAcceptor` не использует. Влияет, если выбор acceptor-а поменяется |

### QF-08: `SocketReuseAddress` по умолчанию `Y`

| Поле | Значение |
|---|---|
| Component | `SocketAcceptor`/`ThreadedSocketAcceptor::onInitialize` (по умолчанию `true`) |
| Root cause | На Windows `SO_REUSEADDR` позволяет второму сокету занять уже слушаемый порт. На Linux такое не допускается для LISTEN-сокета |
| Affected platforms | Windows (подтверждено `repro_qf03`). Linux: второй acceptor отклонён с `EADDRINUSE` во всех вариантах |
| Reproducer | `repro_qf03`, INFO `qf08.second_acceptor_same_port_default_reuse` |
| Detection mechanism | Второй acceptor на тот же порт |
| Associated patch | нет; 0003 при `SocketReuseAddress=N` ставит на Windows `SO_EXCLUSIVEADDRUSE` |
| Upstream | нет записи |
| Status | MITIGATED BY CONFIG (`SocketReuseAddress=N` на Windows). FaultHex сейчас настройку не задаёт, работает только на Linux |
| Pilot impact | Нет для Linux-пилота. Для будущей Windows-версии FaultHex: обязательная настройка |

### QF-09: `AllowedRemoteAddresses` после обработки Logon

| Поле | Значение |
|---|---|
| Component | `SocketConnection.cpp:183`, `ThreadedSocketConnection.cpp:216` |
| Root cause | Проверка адреса выполняется после `Session::next()`, то есть после того, как Logon прошёл через сессию |
| Affected platforms | Все |
| Reproducer | нет |
| Detection mechanism | чтение кода |
| Associated patch | нет |
| Upstream | нет записи |
| Status | SUSPECTED, подтверждён чтением кода (`SocketConnection.cpp:173-183`: `Session::next()` до проверки адреса). Для FaultHex неприменим |
| Pilot impact | Нет, пока FaultHex не полагается на `AllowedRemoteAddresses` (сейчас не задаётся) |

### QF-10: гонка в `ThreadedSocketConnection::disconnect`

| Поле | Значение |
|---|---|
| Component | `ThreadedSocketConnection` |
| Root cause | (по upstream #798) сокет закрывается, пока поток соединения его использует; переиспользование handle теряет Logon |
| Affected platforms | Все |
| Reproducer | нет (не воспроизводилось) |
| Detection mechanism | upstream-отчёт; TSan в Linux-пакете может показать (`threaded *`) |
| Associated patch | нет |
| Upstream | issue #798, открыт |
| Status | KNOWN UPSTREAM. Linux TSan: гонки fd в threaded-шагах во всех вариантах (`close` в `ThreadedSocketAcceptor::onStop` против `recv`), патчами не вносятся |
| Pilot impact | FaultHex не использует threaded-реализации |

### QF-11: `~SocketMonitor` не закрывает `m_connectSockets`

| Поле | Значение |
|---|---|
| Component | `SocketMonitor`, путь `SocketInitiator` |
| Root cause | (по #799/#800) сокеты незавершённого connect не закрываются при разрушении монитора |
| Affected platforms | Все |
| Reproducer | нет; косвенно `resource_stability` (initiator в каждом цикле) |
| Detection mechanism | учёт fd |
| Associated patch | нет (часть PR #800 про initiator не переносилась) |
| Upstream | issue #799, PR #800 |
| Status | KNOWN UPSTREAM. Windows `resource_stability`: прироста handle-ов и сокетов нет (сценарий не создаёт незавершённых connect) |
| Pilot impact | **FaultHex использует `SocketInitiator`.** Утечка возможна при остановке во время переподключения. Нужен целевой сценарий до пилота. Linux: `resource_stability` прироста fd не показал (4 -> 4), целевой сценарий не выполнялся |

### QF-12: разрушение без `stop()`

| Поле | Значение |
|---|---|
| Component | `~SocketAcceptor`, `~SocketInitiator` |
| Root cause | (по #536) деструктор не останавливает поток; UB при разрушении во время работы или старта |
| Affected platforms | Все |
| Reproducer | нет |
| Detection mechanism | upstream-отчёт |
| Associated patch | нет |
| Upstream | issue #536, открыт с 2023 |
| Status | KNOWN UPSTREAM |
| Pilot impact | Нет при текущем коде FaultHex: `BrokerEngine::stop()` вызывает `stop()` до `reset()`. Нужно правило в FaultHex: не разрушать без `stop()`, включая пути исключений |
