# QF-Preflight Linux: отчёт о прогоне

Заполняется по архиву `qfp-results-<время>.tar.gz`. Статусы: PASS / FAIL / BLOCKED / NOT TESTED / NOT APPLICABLE.
Непроведённая проверка - NOT TESTED, а не PASS. Если дефект не воспроизвёлся, это ещё не доказательство его
отсутствия: так и пишется.

## 0. Окружение

| Параметр | Значение (из `env.txt`) |
|---|---|
| Дистрибутив, ядро | |
| GCC | |
| Clang, compiler-rt | |
| CMake, Ninja | |
| glibc, libstdc++ | |
| `vm.mmap_rnd_bits`, `randomize_va_space` | |
| Запуск с `QFP_NETNS` / `QFP_NO_ASLR` | |
| Pin: SHA-256 архива, сверка с git (`step-pin.log`) | |
| SHA-256 деревьев A/B/C совпали с `MANIFEST.txt` | |
| `scan_package.sh` | |

## 1. Сборки (`results/builds/status.txt`, `*.flags.txt`)

| Сборка | Статус | Компилятор и версия | Фактические флаги QuickFIX TU | Предупреждения |
|---|---|---|---|---|
| A-gcc-release | | | | |
| ... | | | | |

## 2. Матрица сценариев (`results/runs/*/summary.tsv`)

Одна строка - один шаг, столбцы - сборки. В ячейке статус; для FAIL - имя проверки, для SANITIZER - ID из классификации.

| Шаг | A-gcc | B-gcc | C-gcc | A-clang | B-clang | C-clang | A-asan-ubsan | B-asan-ubsan | C-asan-ubsan | A-tsan | B-tsan | C-tsan |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| socket_repro_qf01a_3000 | | | | | | | | | | | | |
| ... | | | | | | | | | | | | |

## 3. Original vs patched

| Дефект | A | B | C | Вывод |
|---|---|---|---|---|
| QF-01a | | | | |
| QF-03 | | | | |
| QF-04 | | | | |
| QF-05 | | | | |
| QF-06 | | | | |
| QF-07 | | | | |

## 4. ASan / LSan

| ID | Сборка | Шаг | Тип | Первый кадр QuickFIX | Лог |
|---|---|---|---|---|---|

## 5. UBSan / vptr

| ID | Сборка | Шаг | Место | Совпадает с FaultHex QF-02 (`Session.cpp:664`, `fix44/Message.h:70`) | Лог |
|---|---|---|---|---|---|

Отдельно: сохраняются ли QF-02a и QF-02b в варианте C (ожидание: да, патчи их не трогают).

## 6. TSan

| ID | Сборка | Число отчётов | Уникальных мест | Пример | Изменение A → C |
|---|---|---|---|---|---|
| QF-01a | | | | | |
| QF-01b | | | | | |
| QF-01c | | | | | |
| QF-01d | | | | | |
| QF-07 | | | | | |
| UNCLASSIFIED | | | | | |

## 7. Ресурсы

| Сборка | fd до/после | Потоки до/после | Listener-ы после | Сокеты циклов открыты | TIME_WAIT (INFO) | `runner.txt` |
|---|---|---|---|---|---|---|

## 8. FaultHex (`results/faulthex/<commit12>/status.txt`, `tests.md`; релиз из манифеста и origin/main)

| Прогон | ctest | unit binary | integration binary | Примечание |
|---|---|---|---|---|
| A-gcc | | | | |
| A-clang | | | | |
| A-clang-asan-ubsan (с ignorelist) | | | | |
| A-clang-asan-ubsan-noignore | | | | |
| A-clang-tsan (число отчётов) | | | | |
| C-... | | | | |

| Проверка из запроса | Тест FaultHex | A | C |
|---|---|---|---|
| unit tests | `faulthex_unit_tests` | | |
| integration tests | `faulthex_integration_tests` | | |
| baseline | `cli.demo.baseline` | | |
| recovery | `cli.demo.recovery` | | |
| Duplicate Healthy | `cli.demo.duplicate.healthy` | | |
| Duplicate Buggy (ожидаемый exit 1) | `cli.demo.duplicate.buggy` | | |
| exit-code contracts | `cli.*` | | |
| journal / evidence | (по именам тестов из `tests.md`) | | |
| ASan + UBSan + explicit vptr | preset `clang-asan-ubsan` | | |

Нужен ли vptr ignorelist для QuickFIX: ___ (основание: `C-clang-asan-ubsan-noignore`, классификация отчётов).

## 9. Вердикты

```
PATCH STACK:          ACCEPTED / ACCEPTED WITH CONDITIONS / REJECTED
LINUX VERIFICATION:   PASSED / PARTIAL / NOT EXECUTED / FAILED
FAULTHEX INTEGRATION: GO / CONDITIONAL GO / NO-GO
EXTERNAL PILOT:       GO / CONDITIONAL GO / NO-GO
```

## 10. Отклонения от плана и ограничения прогона
