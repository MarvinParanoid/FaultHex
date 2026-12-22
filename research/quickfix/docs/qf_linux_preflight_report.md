# QF-Preflight Linux: итоговый отчёт

Дата: 2026-12-21. Объект: QuickFIX/C++ `2ce8a60667d95a55cdc57a210f165e19cb757126` (v1.16.0), patch stack 0001-0006.

Этап шёл в две части. Первая (Windows) выполнялась без Linux-машины: подготовлен переносимый комплект (этот каталог)
и задание `linux_agent_prompt.md`, Windows-матрица прогнана на деревьях, подготовленных скриптами комплекта. Вторая
часть, Linux verification (2026-12-21/22), выполнила задание на Linux; её результаты: `linux_verification.md`.
Разделы ниже, где сказано NOT EXECUTED, описывают состояние до неё; актуальные Linux-результаты и вердикты - в
разделе «Linux verification» и в итоговых вердиктах в конце.

## 1. Реестр дефектов

Полный реестр: `defect_registry.md`. Сводка:

| ID | Компонент | Суть | Платформы | Патч | Upstream | Статус |
|---|---|---|---|---|---|---|
| QF-01a | `SocketAcceptor` | `onStop()` до `thread_join`: гонка и use-after-free `m_pServer` | все | 0001 | PR #740 (open) | FIXED BY PATCH (Windows ASan; Linux: краш A в Release, B/C чисто) |
| QF-01b | `Mutex.h` | `lock()` читает состояние до захвата | POSIX (TSan) | нет | нет | OPEN |
| QF-01c | `SessionState` | гонка на `UtcTimeStamp` | все (TSan) | нет | нет | OPEN |
| QF-01d | `SessionState` | bool-флаги без синхронизации | все (TSan) | нет | нет | OPEN |
| QF-02a | `FieldMap::getField<T>` | `reinterpret_cast` к типу поля, UBSan vptr | все (виден только UBSan) | нет | нет | OPEN |
| QF-02b | `fix44/Message.h` | `getHeader()` приводит `FIX::Header` к `FIX44::Header` | все (виден только UBSan) | нет | нет | OPEN |
| QF-03 | acceptor-ы, WIN32 `socket_createpair` | bind только на `INADDR_ANY` | все; createpair только Windows | 0002, 0006 | нет | FIXED BY PATCH (Windows, Linux) |
| QF-04 | `socket_createAcceptor`, acceptor-ы | сокеты остаются после частичной инициализации | все | 0003, 0004 | #799 (open, частично) | FIXED BY PATCH (Windows, Linux) |
| QF-05 | `SocketServer::close` | двойной close listener-а | все | 0005 | нет | FIXED BY PATCH (Windows, Linux) |
| QF-06 | `socket_createAcceptor` | потеря кода ошибки | все | 0003 | нет | FIXED BY PATCH (Linux: усиленный тест находит мутацию; Windows: усиленный тест не запускался) |
| QF-07 | `ThreadedSocketAcceptor` | утечка listener-а при раннем `stop()` (прежний Windows-QF-02) | все | 0001 (+0004) | PR #740 | FIXED BY PATCH (Windows, Linux) |
| QF-08 | `SessionSettings` | `SocketReuseAddress` по умолчанию `Y` | все | нет (конфигурация) | нет | MITIGATED BY CONFIG |
| QF-09 | `Session` | `AllowedRemoteAddresses` проверяется после Logon | все | нет | нет | SUSPECTED |
| QF-10 | `ThreadedSocketConnection::disconnect` | гонка | все | нет | #798 (open) | KNOWN UPSTREAM |
| QF-11 | `SocketInitiator` / `SocketMonitor` | утечка `m_connectSockets` | все | нет | #799, PR #800 (open) | KNOWN UPSTREAM |
| QF-12 | `~SocketAcceptor`, `~SocketInitiator` | разрушение без `stop()` | все | нет | #536 (open) | KNOWN UPSTREAM |

## 2. Первоначальный QF-02 (vptr)

В документации FaultHex QF-02 означает нарушения UBSan vptr внутри QuickFIX. Из-за них в FaultHex есть ignorelist
`[vptr] src:*quickfix-src/*`. Windows-этап по ошибке назвал QF-02 другой дефект, утечку listener-а. Теперь это QF-07,
а за QF-02 сохранён исходный смысл: QF-02a и QF-02b.

Состояние: **OPEN**.

- Патчи 0001-0006 эти места не трогают; основание - сами файлы патчей.
- Чистый прогон MSVC ASan ничего не говорит о QF-02: ASan не проверяет динамический тип. `clang-cl` не поддерживает
  `-fsanitize=vptr` для `x86_64-pc-windows-msvc`, у MSVC нет UBSan.
- На Linux не проверялся. Сценарий `vptr_probe` проходит оба пути (`Session::persist` → `getField<MsgSeqNum>` и
  `FIX44::Message::getHeader`). Сборки `clang-asan-ubsan` (без ignorelist) и `clang-ubsan-collect`, а также
  `faulthex_compat.sh` (`clang-asan-ubsan-noignore`), должны показать, остаются ли отчёты.
- Ожидание, не факт: отчёты QF-02a и QF-02b есть во всех вариантах, ignorelist FaultHex остаётся нужен.

## 3. Ревью патчей

Полностью: `patch_review.md`.

| Патч | Дефект | Вердикт | Условие |
|---|---|---|---|
| 0001 | QF-01a, QF-07 | ACCEPT | не покрывает `stop()` из другого потока при `block()`/`poll()` |
| 0002 | QF-03 | ACCEPT WITH CONDITIONS | только IPv4; SSL-acceptor-ы отвергают настройку; новая настройка - расхождение с upstream |
| 0003 | QF-04, QF-06 | ACCEPT WITH CONDITIONS | `SO_EXCLUSIVEADDRUSE` при `SocketReuseAddress=N` меняет поведение на Windows |
| 0004 | QF-04, QF-07 | ACCEPT WITH CONDITIONS | крупнейший патч, переписывает владение listener-ом в `ThreadedSocketAcceptor`; нужен TSan на Linux |
| 0005 | QF-05 | ACCEPT | - |
| 0006 | QF-03 | ACCEPT | только WIN32 |

Сетевой слой не переписан. Все изменения ограничены acceptor-ами, `SocketServer` и `socket_createAcceptor`.

## 4. Linux matrix

На момент Windows-части: **NOT EXECUTED**, Linux-среды не было. Выполнено позже: `linux_verification.md`, раздел 3.

Подготовлено: `scripts/build_matrix.sh` и `scripts/run_matrix.sh`. Варианты A/B/C × `gcc-release`, `clang-release`,
`clang-asan-ubsan`, `clang-ubsan-collect`, `clang-tsan`, плюс `gcc-ssl-compile`.

Что всё-таки проверено для Linux-кода:

| Проверка | Статус |
|---|---|
| `bash -n` всех скриптов | PASS |
| `clang++ --target=x86_64-pc-linux-gnu -fsyntax-only` патченых и исходных файлов QuickFIX, `platform_linux.cpp`, `hooks_linux.cpp`, `qf_preflight.cpp` по заголовкам Arch (glibc 2.44, libstdc++ из gcc 16.2.1, linux-api-headers 7.4) | PASS (только синтаксис: нет линковки, нет запуска) |
| Сборка, запуск, санитайзеры | NOT EXECUTED |

## 5. Original vs patched (Windows, MSVC)

Подробно: `results_windows.md`.

| Дефект | Сценарий | A | B | C |
|---|---|---|---|---|
| QF-01a | `repro_qf01a`, `r3_stop_early` под ASan | heap-use-after-free | нет отчётов | нет отчётов |
| QF-07 | `repro_qf07 500 0` | 500/500 утечек (ASan: 499/500) | 0 | 0 |
| QF-07 | `repro_qf07 20 300`, `r3` | 20/20, 199/200 | 0 | 0 |
| QF-03 | `repro_qf03`, `r6_loopback` | bind на `0.0.0.0` | bind на `0.0.0.0` | только 127.0.0.1 |
| QF-03 | `config_validation` | 11 из 11 значений приняты молча | то же | 12/12 PASS |
| QF-04 | `partial_init`, `partial_init_exception`, `r7_second_bind` | сокеты остаются, повторный start: 10048 | то же | PASS |
| QF-05 | `double_close 5` | 10 × WSAENOTSOCK | 5 × WSAENOTSOCK | 0 |
| регрессия | `r1`, `r2`, `r5`, `r8`, `r9`, `client_disconnect`, `resource_stability` | PASS, кроме threaded `r1` (QF-07) | PASS | PASS |

Итого шагов (PASS из 35): A-rel 18, B-rel 22, C-rel 35; A-asan 16 (2 шага остановлены ASan), B-asan 22, C-asan 35.

QF-06 этот план не различает: код ошибки сообщается во всех вариантах. Подробности в `results_windows.md`.

## 6. ASan

Windows, MSVC `/fsanitize=address` на всех целях, включая QuickFIX:

- A: 2 отчёта `heap-use-after-free`, оба QF-01a. Чтение в `SocketServer::close` ← `SocketAcceptor::onStop` ←
  `Acceptor::stop`; освобождение в `SocketServer::~SocketServer` ← `SocketAcceptor::onStart` в потоке acceptor-а.
- B и C: отчётов нет за 3000 итераций `repro_qf01a` и 200 итераций `r3_stop_early`. Это не доказательство
  отсутствия гонки: TSan не выполнялся.
- Других отчётов ASan нет ни в одном варианте. Отчётов об утечках нет: LSan на Windows недоступен.

Linux ASan и LSan: на момент Windows-части NOT EXECUTED; выполнено позже, `linux_verification.md`, раздел 5.1.

## 7. UBSan / vptr

- Windows: NOT APPLICABLE. У MSVC нет UBSan, `clang-cl` не поддерживает vptr.
- Linux: выполнено позже, `linux_verification.md`, раздел 5.2: QF-02a/b сохраняются в A, B и C.
- QF-02 остаётся OPEN, см. раздел 2.

## 8. TSan

- Windows: NOT APPLICABLE, TSan для MSVC не существует.
- Linux: выполнено позже, `linux_verification.md`, раздел 5.3.
- Конфигурация `clang-tsan` подготовлена: suppression-файлов нет, `halt_on_error=0`, чтобы собрать все отчёты.
- QF-01b, QF-01c, QF-01d остаются OPEN. Подтверждено ли, что 0001 убирает отчёты QF-01a, а 0004 не добавляет новых
  гонок, - неизвестно.

## 9. Ресурсы

Windows, `resource_stability 20`:

| Сборка | socket: handles | threaded: handles | Потоки | Listener-ы | TIME_WAIT |
|---|---|---|---|---|---|
| A-rel | 113 → 113 | 113 → 113 | ≤ исходного | 0 | 20 / 20 |
| B-rel | 112 → 112 | 113 → 113 | ≤ исходного | 0 | 21 / 21 |
| C-rel | 69 → 69 | 70 → 70 | ≤ исходного | 0 | 20 / 21 |
| A-asan | 139 → 139 | 139 → 139 | ≤ исходного | 0 | 20 / 20 |
| B-asan | 138 → 138 | 139 → 139 | ≤ исходного | 0 | 20 / 20 |
| C-asan | 95 → 95 | 96 → 96 | ≤ исходного | 0 | 20 / 20 |

Выводы:

- Утечек handle-ов, потоков и listener-ов за 20 нормальных циклов нет ни в одном варианте.
- Уровень handle-ов между процессами разных вариантов различается: у C на 44 меньше, чем у A и B. Внутри каждого прогона он
  стабилен. Причина не выяснена, выводов из межпроцессного сравнения не делается.
- Утечки при раннем `stop()` (QF-07) и при неудачном `start()` (QF-04) ловят отдельные сценарии, см. раздел 5.
- TIME_WAIT - состояние ядра после активного закрытия соединений. Процессу оно не принадлежит и учитывается
  отдельно (INFO).
- Ресурсы sanitizer runtime и тестовой инфраструктуры отдельно не выделялись. Сравниваются только числа до и после
  циклов внутри одного процесса, поэтому постоянная доля runtime на вывод не влияет. На Linux не проверялось.

## 10. Совместимость с FaultHex

На момент Windows-части **NOT EXECUTED**; выполнено позже, `linux_verification.md`, раздел 8. FaultHex собирается только на Linux: на других платформах CMake останавливается с FATAL.

Подготовлено: `scripts/faulthex_compat.sh`. Скрипт работает в отдельном worktree и подставляет дерево через
`FETCHCONTENT_SOURCE_DIR_QUICKFIX`. Прогоны:

- релизный коммит из манифеста (`v0.1.0-alpha.1`), варианты A и C;
- `origin/main`, вариант C.

Presets: `gcc`, `clang`, `clang-asan-ubsan`. Дополнительно:

- `clang-asan-ubsan-noignore`: без vptr ignorelist; отвечает, нужен ли он ещё;
- `clang-tsan`.

Ответ на вопрос «нужен ли ещё vptr ignorelist»: неизвестно. Ожидание: нужен (раздел 2). Ignorelist в `main` не
менялся.

Изменения FaultHex в этой ветке: только добавлен `research/quickfix/`. Код FaultHex, presets, pin и ignorelist
не тронуты.

## 11. Ограничения

- Нет ни одного Linux-прогона: всё, что касается GCC, Clang, UBSan, TSan и FaultHex, не проверено.
- `hooks_linux.cpp` (`--wrap`) и `platform_linux.cpp` (`/proc`) проверены только синтаксически.
- Windows-сборки: только MSVC; `clang-cl` не собирался. Windows-харнес использует перехват import-слотов, а не
  сетевую изоляцию.
- `classify.py` проверен только на синтетических образцах.
- SSL-сборка не выполнялась ни на одной платформе.
- `verify_pin.sh --git` на Windows показывает 15 различий в symlink-ах `src/python3`. Это ограничение Git for
  Windows; на Linux ожидается полное совпадение, не проверено.

## 12. Рекомендации по патчам

| Патч | Рекомендация |
|---|---|
| 0001 | оставить; удалить при pin с PR #740 |
| 0002 | оставить до решения upstream или до собственного loopback-transport FaultHex; FaultHex должен задавать `SocketAcceptAddress=127.0.0.1` |
| 0003 | оставить; часть `SO_EXCLUSIVEADDRUSE` обсуждать отдельно |
| 0004 | оставить при условии чистого TSan на Linux для `ThreadedSocketAcceptor` |
| 0005 | оставить |
| 0006 | оставить; на Linux не действует |

## 13. Предложение по интеграции

Полностью: `integration_proposal.md`. Не реализовано.

- Pin остаётся immutable (commit и SHA-256 архива).
- Патчи лежат отдельно (`third_party/quickfix-patches/`); порядок задаёт `series`.
- SHA-256 у series, у каждого патча, у изменяемых файлов до и после.
- Применение через `cmake -P`, fail-fast, без тихого пропуска; Linux и Windows.
- Критерии удаления указаны для каждого патча.
- Предусловие: Linux-прогон этого комплекта.

## 14. Upstream contributions

Ничего не отправлялось. Кандидаты, после решения владельца проекта:

- 0001: поддержать PR #740 воспроизведением `repro_qf01a`/`repro_qf07`;
- 0003 и 0005: самостоятельные небольшие PR;
- 0004: связать с #799;
- 0002: сначала issue, имя настройки должно согласовать upstream.

## 15. Команды

Linux: `README.md`, раздел 5, и `linux_agent_prompt.md`. Windows: `README.md`, раздел 6.

## Linux verification

Полностью: `linux_verification.md`. Кратко:

- Вариант C: во всех пяти конфигурациях (gcc и clang Release, ASan+UBSan, UBSan collect, TSan) ни одной проверки
  FAIL, ни одного CRASH или TIMEOUT; новых мест санитайзеров относительно A нет.
- A на Linux: QF-01a - SIGSEGV в Release; QF-07, QF-03, QF-04 (LSan), QF-05 воспроизводятся; B закрывает QF-01a и
  QF-07.
- QF-02a/b сохраняются в A, B и C (46 мест vptr внутри QuickFIX); vptr ignorelist FaultHex остаётся нужен.
- QF-01b/c/d сохраняются в A, B и C в том же объёме; патчи их не вносят и не устраняют. TSan FaultHex по QF-01a:
  42 -> 0.
- QF-06: на Linux код подменяется через `shutdown()`; тест усилен и находит мутацию.
- FaultHex с C: 144/144 на релизе и 171/171 на `main` (M0.8).
- Найдены и исправлены два дефекта комплекта (vptr при линковке на Clang 23, преждевременный выход `run_matrix.sh`).

## Вердикты (Windows-часть, исходные)

```
PATCH STACK:          ACCEPTED WITH CONDITIONS
LINUX VERIFICATION:   NOT EXECUTED
WINDOWS VERIFICATION: PASSED (MSVC Release и ASan; UBSan и TSan на Windows NOT APPLICABLE)
FAULTHEX INTEGRATION: NO-GO до Linux-прогона; затем CONDITIONAL GO
EXTERNAL PILOT:       NO-GO
```

- PATCH STACK: все шесть патчей прошли ревью. Условия - у 0002-0004. Windows-матрица подтверждает заявленные
  исправления.
- LINUX VERIFICATION: Linux-среды не было.
- WINDOWS VERIFICATION: вариант C: 35/35 в Release и под ASan. A и B воспроизводят дефекты, которые закрывает стек. Отчётов ASan в C нет. UBSan, vptr и TSan на Windows недоступны: они не входят в этот вердикт.
- FAULTHEX INTEGRATION: FaultHex - Linux-only. Без Linux-прогона нет ни одного результата совместимости.
- EXTERNAL PILOT: открыты QF-02a/b, QF-01b/c/d, QF-09; нет Linux-данных.

## Итоговые вердикты после Linux verification

```
PATCH STACK:               ACCEPTED WITH CONDITIONS
LINUX VERIFICATION:        PASSED
WINDOWS/LINUX PARITY:      CONFIRMED (12 расхождений, все объяснены)
FAULTHEX M0.9 INTEGRATION: CONDITIONAL GO
EXTERNAL PILOT:            NO-GO
```

Условия и разделение открытых проблем: `linux_verification.md`, раздел 11. Windows-портирование FaultHex можно
начинать с текущим стеком; отдельный этап исправлений QuickFIX нужен до внешнего пилота (QF-02, QF-01b/c/d, QF-11).
