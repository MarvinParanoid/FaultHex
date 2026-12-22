# Повторное независимое ревью патчей 0001-0006

Объект ревью: `research/quickfix/patches/` (стек поверх pinned `2ce8a606`; дерево варианта C совпадает с SHA-256 `tree.C.sha256` из `MANIFEST.txt`).

Ревью выполнялось заново, по коду дерева варианта C. Выводы Windows-этапа не принимались на веру. В ходе ревью
найдены два дефекта самих патчей. Они исправлены в этом этапе (0002 v2 и 0004 v2) и описаны ниже.

Комплект Windows-этапа (до ревизий v2) в этот комплект не входит.

Связь с проверками: в столбце «Проверка» указаны сценарии `tests/plan.txt`. Результаты Windows-прогонов приведены
в итоговом отчёте, Linux-прогонов - в `linux_verification.md` (выводы по каждому патчу: раздел 10 там же).

## Сводка

| Патч | Строк (+/-) | Дефект | Минимальный | Поведение по умолчанию меняется | Зависит от | Вердикт |
|---|---|---|---|---|---|---|
| 0001 | 1/1 | QF-01a, QF-07 | да (PR #740 без изменений) | порядок shutdown: `onStop` после выхода потока | - | ACCEPT |
| 0002 | 69/13 | QF-03 | нет, но в пределах одной настройки | нет, пока `SocketAcceptAddress` не задан; с ним - строгая проверка | - | ACCEPT WITH CONDITIONS |
| 0003 | 20/0 | QF-04 (часть #799), QF-06 | да | Windows и `SocketReuseAddress=N`: добавлен `SO_EXCLUSIVEADDRUSE` | 0002 (сигнатура `socket_createAcceptor`) | ACCEPT WITH CONDITIONS |
| 0004 | 71/41 | QF-04, QF-07 (владение) | нет: `ThreadedSocketAcceptor` переписан в пределах `onInitialize`/`onStop`/accept-потока | listener threaded-acceptor-а закрывается при ошибке accept вне stop | 0001, 0003 | ACCEPT WITH CONDITIONS |
| 0005 | 3/3 | QF-05 | да | нет | - | ACCEPT |
| 0006 | 2/3 | QF-03 (WIN32 createpair) | да | только WIN32: сигнальная пара на 127.0.0.1 | 0002 | ACCEPT |

## 0001: `onStop()` после `thread_join`

```diff
   m_stop = true;
-  onStop();
   if (m_threadid) {
     thread_join(m_threadid);
   }
   m_threadid = 0;
+  onStop();
```

| Аспект | Вывод |
|---|---|
| Соответствие причине | Точно. Первопричина QF-01a и QF-07 в том, что `onStop()` работает с состоянием, которым ещё владеет поток acceptor-а (`m_pServer`, `m_threads`). После join поток закончил `onStart`, и `onStop` работает с объектом единолично |
| Порядок завершения потоков | `SocketAcceptor`: поток видит `isStopped()` (опрос `select` с таймаутом 1 с), выполняет до 5 с цикла logout, закрывает и удаляет `m_pServer`; затем join возвращается, `onStop` видит `m_pServer == 0`. `ThreadedSocketAcceptor`: главный поток acceptor-а выполняет только `onStart` (запуск accept-потоков) и выходит; после join `onStop` видит все accept-потоки в `m_threads`, закрывает их сокеты и ждёт их |
| Возможность зависания `thread_join` | Новый join не добавлен: тот же join, изменён только порядок. Риск зависания тот же, что был: поток `SocketAcceptor` выходит по `m_stop` не позже таймаута `select` (1 с) плюс 5 с logout-цикла. Наблюдаемая длительность stop на Windows: см. отчёт (`r1.repeated_start_stop` max stop ms). Если колбэк приложения в потоке acceptor-а блокируется, join ждёт его - так было и до патча |
| Повторные start/stop | `m_threadid = 0` до `onStop`, `m_processing` сбрасывается после. Повторный start того же объекта: `r1.same_object_restart` (INFO) |
| Частично завершённый start | Если `start()` бросил до `thread_spawn`, поток не создан, `m_threadid == 0`, `stop()` не ждёт и вызывает `onStop` - как раньше. Освобождение ресурсов неудачного start - задача 0004 |
| `start()` / `block()` / `poll()` | Исправление действует только для `start()`. В `block()` поток - вызывающий. Если `stop()` вызывают из другого потока, `m_threadid == 0`, join не ждёт, и гонка QF-01a остаётся. `poll()` + `stop()` из одного потока безопасны. FaultHex использует только `start()`/`stop()` |
| Destructor path | Не меняется. Разрушение без `stop()` (#536, QF-12) не покрыто |
| Lifetime и ownership | Чётче, чем до патча: в `SocketAcceptor` сервером владеет поток до своего выхода; после join владелец - `onStop` (там `m_pServer` уже 0) |
| Exception safety | Не меняется |
| Совместимость API | Полная |
| Побочные эффекты | `SocketAcceptor`: listener закрывается в конце `onStart`, то есть до 1 с + 5 с позже, чем раньше (раньше `onStop` закрывал его сразу). В этом окне listener может принять соединение; сессии к этому моменту уже `logout`+`unregister`, соединение будет отклонено на Logon. Для FaultHex: остановка брокера может длиться дольше, это учитывается в таймаутах |
| Удаление после upstream | Удалить, когда PR #740 или эквивалент войдёт в pinned-версию QuickFIX. Критерий: в `Acceptor::stop` нового pin `onStop()` вызывается после `thread_join` |

## 0002: `SocketAcceptAddress`

| Аспект | Вывод |
|---|---|
| Семантика | Новая настройка сессии `SocketAcceptAddress`: IPv4-литерал в точечной нотации, на который acceptor открывает listener порта сессии. Применяется к `SocketAcceptor` и `ThreadedSocketAcceptor` |
| Отсутствие настройки | Поведение не меняется: `INADDR_ANY`, как в upstream. В `socket_createAcceptor` пустой адрес и `nullptr` означают `INADDR_ANY`, но в acceptor-ы пустая строка не попадает: `onConfigure` её отклоняет (ниже) |
| Некорректная конфигурация | `ConfigError` из `onConfigure` до создания каких-либо сокетов (`validateAcceptAddresses`). Отклоняются: пустое значение, `0`, `127.1`, восьмеричные и шестнадцатеричные формы, имена хостов, `256.0.0.1`, IPv6, разные адреса для одного `SocketAcceptPort` |
| Нет неявного fallback на wildcard | Обеспечено тремя слоями: проверка в `onConfigure` (через `inet_pton(AF_INET)`, без `inet_addr`); `socket_createAcceptor` при непустом адресе, который не разобрался, возвращает `INVALID_SOCKET_HANDLE` вместо `INADDR_ANY`; SSL-acceptor-ы, которые адрес не поддерживают, отвергают настройку (`ConfigError`), а не игнорируют её |
| Найдено при ревью и исправлено (v2) | В версии Windows-этапа: (1) `inet_addr` принимал `0` (это wildcard), `127.1` и восьмеричные формы; (2) `SSLSocketAcceptor`/`ThreadedSSLSocketAcceptor` молча игнорировали адрес и слушали wildcard; (3) при разных адресах на одном порту побеждал первый молча |
| Lifetime/ownership | Новых ресурсов нет |
| Exception safety | Проверка бросает до создания ресурсов |
| Совместимость API | Расширена сигнатура `socket_createAcceptor(port, reuse, address = 0)` и `SocketServer::add(..., address = "")`: аргументы по умолчанию, исходный код вызывающих компилируется без изменений. ABI свободных функций и методов меняется (другая сигнатура): разделяемую `libquickfix` нельзя подменить без пересборки потребителей. FaultHex линкует статически. Новый protected static `Acceptor::validateAcceptAddresses` |
| Побочные эффекты | Конфигурация с `SocketAcceptAddress`, которая раньше молча игнорировалась (например, перенесённая из QuickFIX/J), теперь либо работает, либо даёт `ConfigError` |
| Различия Windows и POSIX | `inet_pton` на Windows требует `ws2tcpip.h` (добавлен под `_MSC_VER`) и `_WIN32_WINNT >= 0x0600`. Для MinGW include не добавлен (не проверялось) |
| Остатки | Только IPv4. Путь «неверный адрес в `socket_createAcceptor`» не выставляет код ошибки (до него не доходит, см. QF-06). Компиляция SSL-файлов на Windows не проверялась (нет OpenSSL); на Linux `gcc-ssl-compile` собирается (12 предупреждений deprecated OpenSSL 3 API, все в upstream-коде, не в патче) |
| Зависимости | Нет |
| Удаление после upstream | Upstream-аналога нет. Удалить можно, если upstream примет эквивалентную настройку (имя может отличаться: тогда меняется и конфигурация FaultHex) или если FaultHex обеспечит loopback иначе (сетевой namespace, собственный transport). До тех пор это постоянный локальный патч |
| Условия | Компиляция SSL-acceptor-ов (Linux, `--with-ssl`); Linux-прогон `config_validation`, `r6_loopback` |

## 0003: закрытие сокета на ошибке bind/listen, сохранение кода ошибки

| Аспект | Вывод |
|---|---|
| Ownership на всех путях ошибки | Разбор адреса теперь выполняется до `::socket`, поэтому на этом пути сокета ещё нет. Ошибка `socket()` - сокета нет. Ошибка `bind`, ошибка `listen` - сокет закрывается внутри функции. Успех - владение у вызывающего. `setsockopt` ошибок не возвращает (как в upstream) |
| Сохранение кода ошибки | `socket_close_keep_error` сохраняет и восстанавливает `WSAGetLastError()`/`errno` вокруг close. Проверки `r7.rejection_reports_address_in_use`, `pi.failure_reports_address_in_use` требуют точный код (`EADDRINUSE`/`WSAEADDRINUSE`) |
| Windows и POSIX | Windows: `closesocket` при успехе может обнулить код последней ошибки (наблюдалось, QF-06). POSIX: успешный `close` не меняет `errno`, но `socket_close` вызывает `shutdown()` до `close()`, и на неподключённом сокете `shutdown` ставит `ENOTCONN`. Без `socket_close_keep_error` код `EADDRINUSE` на Linux подменяется (подтверждено `scripts/qf06_mutation.sh`), поэтому сохранение нужно на обеих платформах. `SO_EXCLUSIVEADDRUSE` только `#ifdef _WIN32` |
| Reuse semantics | `SocketReuseAddress=Y` (по умолчанию): без изменений на обеих платформах. `N` на POSIX: без изменений. `N` на Windows: **новое** - `SO_EXCLUSIVEADDRUSE`. Это изменение семантики reuse, а не только утечки. Документировано Microsoft как защита от захвата порта. На этом хосте эффект не наблюдаем: pristine уже отклоняет `SO_REUSEADDR`-захват (WSAEACCES). Rebind после stop с `N` и TIME_WAIT прошёл (`r5.rebind_with_reuse_n`, INFO) |
| Lifetime | Нет новых владельцев |
| Exception safety | Функция не бросает |
| Совместимость API | Без изменений, кроме сигнатуры из 0002 |
| Побочные эффекты | `HttpServer` вызывает `socket_createAcceptor(port, true)`: поведение не меняется. Если `SO_EXCLUSIVEADDRUSE` нежелателен, его можно вынести в отдельный патч: он не нужен для QF-04/QF-06 |
| Зависимость | Текстовая от 0002 (общая функция). Логически независим |
| Удаление после upstream | Часть про close - когда PR #800 или аналог войдёт в pin **с** сохранением кода ошибки (в #800 сейчас регрессия QF-06). Часть `SO_EXCLUSIVEADDRUSE` - только если upstream примет её или FaultHex откажется от Windows |
| Условия | Решение по `SO_EXCLUSIVEADDRUSE`: оставить в 0003 или выделить |

## 0004: освобождение listener-ов при неудачной инициализации

| Аспект | Вывод |
|---|---|
| Очистка после частичной инициализации | `SocketAcceptor`: и `SocketException`, и любое другое исключение из `onInitialize` вызывают `releaseServer()` (удаление `m_pServer`, очистка `m_portToSessions`, `m_sessionToPort`). `ThreadedSocketAcceptor`: весь цикл в `try`, `catch (...)` вызывает `closeListeners()` и пробрасывает исключение |
| Найдено при ревью и исправлено (v2) | В версии Windows-этапа исключение, отличное от `SocketException` (например, `ConfigError` от `getInt` на `SocketSendBufferSize=abc`), оставляло открытые listener-ы и висящий `m_pServer` в обоих acceptor-ах. Проверка `partial_init_exception` |
| Повторная попытка запуска | `Acceptor::start` сбрасывает `m_processing` при исключении. После освобождения ресурсов повторный `start()` того же объекта проходит заново через `onConfigure`/`onInitialize` (`pi.retry_start_after_failure`, `pi.logon_after_retry`). При неизменной ошибочной конфигурации повтор даёт ту же ошибку без накопления сокетов (`pie.retry_fails_the_same_way`) |
| Утечки при исключениях | Сокет, созданный `socket_createAcceptor` и ещё не добавленный в `m_sockets`, может утечь, если `m_socketToPort[socket] = port` или `m_sockets.insert` бросит `bad_alloc`. Окно - между двумя вставками; не исправлялось (вероятность пренебрежимая, исправление усложнит код) |
| Единственный владелец закрытия listener-а (threaded) | Listener закрывает тот, кто удалил запись из `m_threads` под `m_mutex`: `onStop` (взял копию и очистил карту) или accept-поток (`removeThread` вернул `true`). Двойного close нет |
| Изменение поведения | Если accept-поток `ThreadedSocketAcceptor` выходит не по stop (ошибка `accept`: `EMFILE`, `ENFILE`, на некоторых системах `ECONNABORTED`), listener теперь закрывается. Раньше он оставался открытым, но его никто не обслуживал: клиенты висели в backlog. Теперь клиенты получают отказ соединения. Приём на этом порту прекращается навсегда в обоих случаях. **Наблюдаемое изменение**, задокументировать |
| После `onStop` | `m_sockets` и `m_socketToPort` очищаются, чтобы повторный `start()` не запускал потоки на закрытых дескрипторах |
| Shutdown | `onStop` threaded-acceptor-а держит `m_mutex` до 5 с в цикле ожидания logout (busy-wait, было до патча). Не менялось |
| Совместимость API | `removeThread` (private) возвращает `bool`; новые private `closeListeners`, `releaseServer`. Публичный API без изменений |
| Зависимости | 0001 (без него accept-потоки могут стартовать после `onStop`, QF-07); 0003 (закрытие внутри `socket_createAcceptor`, иначе дублирование) |
| Удаление после upstream | Когда upstream освобождает ресурсы в `onInitialize` на всех путях (сейчас нет записи, кроме части #799/#800 для `socket_createAcceptor`). Отдельно: правило владения в accept-потоке нужно, пока не влит 0001-эквивалент |
| Условия | Принять изменение поведения при ошибке `accept`; Linux-прогон `partial_init*`, `repro_qf07` под TSan |

## 0005: `SocketServer::close` убирает listener-ы из монитора

```diff
-    socket_handle socket = socketWithInfo.first;
-    socket_close(socket);
-    socket_invalidate(socket);
+    m_monitor.drop(socketWithInfo.first);
   }
+  m_socketToInfo.clear();
+  m_portToInfo.clear();
```

| Аспект | Вывод |
|---|---|
| Единственный владелец | После патча listener закрывает только `SocketMonitor::drop` (close + удаление из `m_readSockets`), и `~SocketMonitor` его больше не видит |
| Нет double close | `double_close`: 0 ошибок `WSAENOTSOCK` на Windows |
| Инвалидизация | `socket_invalidate(socket)` до патча меняла локальную копию и ничего не делала. Теперь дескриптор удаляется из всех карт `SocketServer` и множеств монитора |
| Побочные эффекты | `drop` кладёт дескриптор в `m_dropped`; при следующем `block()` монитор вызовет `onDisconnect` стратегии. Для listener-а `SocketAcceptor::onDisconnect` не находит соединение и ничего не делает. В `start()`-режиме `block()` после `close()` не вызывается: сервер сразу удаляется. В `poll()`-режиме после `stop()` сервер не удаляется (было до патча); если после `stop()` снова вызвать `poll()`, `onDisconnect` получит номер, который на Linux уже может принадлежать другому дескриптору. Использование вне контракта |
| Совместимость API | Без изменений |
| Удаление после upstream | Когда upstream перестанет закрывать listener-ы мимо монитора. Записи нет, это кандидат на issue |

## 0006: WIN32 `socket_createpair` на 127.0.0.1

| Аспект | Вывод |
|---|---|
| Создание и уничтожение | Временный listener на `127.0.0.1:0`, connect на `127.0.0.1`, accept, close listener. Пара закрывается `~SocketMonitor` (`m_signal` явно, `m_interrupt` через `m_readSockets`). Лишних ресурсов после shutdown нет: `resource_stability`, `r4.no_listeners_after_shutdown` |
| Изоляция Windows-специфики | Изменён только блок `#ifdef _MSC_VER`. На POSIX используется `socketpair(AF_UNIX)`, патч не действует (NOT APPLICABLE) |
| Остатки (было до патча) | Нет проверки ошибок: если listener не создан, дальше используется `INVALID_SOCKET`. Между `listen` и `connect` другой локальный процесс может подключиться к эфемерному порту первым, и `accept` вернёт его соединение. Раньше подключиться мог и удалённый узел (listener на `INADDR_ANY`), теперь только локальный процесс. MinGW (`_WIN32` без `_MSC_VER`) идёт по POSIX-ветке с `socketpair`, которого в Winsock нет. Это проблема upstream вне патча, не проверялась |
| Удаление после upstream | Если upstream перейдёт на `AF_UNIX` на Windows 10+ или на loopback |
| Зависимость | Сигнатура из 0002 |

## Общие выводы

- Все шесть патчей не выходят за рамки acceptor-ов и `socket_createAcceptor`. Сетевой слой не переписан.
- Ни один патч не трогает QF-01b/c/d (TSan, `Mutex`, `SessionState`) и QF-02a/b (vptr).
- Порядок применения фиксирован `patches/series`, каждый следующий патч текстово опирается на предыдущий.
- Вариант C проверен как побайтно равный дереву, в котором велась разработка, и дереву `git checkout` pinned-коммита с применённой серией (`tree.C.sha256`).

## Linux verification (2026-12-22)

Условия из этого ревью, которые требовали Linux, выполнены (`linux_verification.md`):

- 0002: `config_validation` 12/12 и `r6_loopback` в C; SSL-acceptor-ы компилируются (`gcc-ssl-compile`).
- 0003: QF-06 на Linux существует (подмена на `ENOTCONN`); усиленный тест его находит.
- 0004: `partial_init*` и `repro_qf07` в C проходят; TSan не показал новых гонок в `ThreadedSocketAcceptor`
  (только `Mutex::lock`, QF-01b, как в A и B).
- 0001: в A на Linux QF-01a виден как SIGSEGV в Release; в B и C не воспроизведён.
- 0006: на Linux NOT APPLICABLE.
- ABI: 0002 удаляет `socket_createAcceptor(int,bool)` и `SocketServer::add(int,bool,bool,int,int)` в пользу новых
  сигнатур; 0004 добавляет закрытые методы. Поля и раскладка классов не меняются.
