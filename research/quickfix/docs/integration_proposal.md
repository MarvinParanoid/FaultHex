# Предложение: постоянная интеграция patch stack QuickFIX в FaultHex

Статус: предложение. В репозитории FaultHex ничего не реализовано. Решение о реализации принимается отдельно.

## 1. Требования

Требования из запроса и как предложение их выполняет:

| Требование | Как выполняется |
|---|---|
| Immutable pin QuickFIX сохраняется | `FetchContent_Declare(quickfix URL <codeload>/<commit> URL_HASH SHA256=<pin>)` остаётся как есть. Патч применяется поверх проверенного архива |
| Патчи отдельно от исходников зависимости | `third_party/quickfix-patches/`: `series`, `*.patch`, `manifest.cmake` (суммы), `README.md` (ID, upstream, критерии удаления) |
| Детерминированный порядок | Порядок задаётся только файлом `series`; его SHA-256 записан в `manifest.cmake` |
| Проверка контрольных сумм | SHA-256 каждого патча и `series`; SHA-256 каждого изменяемого файла до и после применения |
| Fail-fast при несовместимости | Любое несовпадение суммы, `git apply --check` с ошибкой или неожиданное состояние файла дают `FATAL_ERROR` на этапе configure |
| Запрет silent patch skipping | Нет ветки «пропустить». Состояние «уже применено» признаётся только при точном совпадении сумм всех изменяемых файлов с ожидаемыми и пишется в лог. Локальная подмена исходников (`FETCHCONTENT_SOURCE_DIR_QUICKFIX`) проверяется тем же способом (раздел 3) |
| Повторная конфигурация CMake воспроизводима | Шаг идемпотентен: второй configure видит суммы «после» и ничего не меняет |
| Чистая сборка воспроизводима | Результат проверяется суммами «после», а не фактом применения |
| Linux и Windows | Один CMake-скрипт; `git apply` есть на обеих платформах; `.gitattributes` исключает конвертацию концов строк в патчах |
| Нет зависимости от исследовательского каталога | Всё хранится в репозитории FaultHex; исследовательский пакет используется только как источник файлов при переносе |

## 2. Предлагаемая раскладка

```
third_party/quickfix-patches/
  README.md            ID дефекта, upstream-ссылка, критерий удаления для каждого патча
  series               порядок применения
  manifest.cmake       SHA-256: series, каждый патч, каждый изменяемый файл до и после
  0001-...patch ... 0006-...patch
cmake/ApplyQuickfixPatches.cmake   скрипт для cmake -P
.gitattributes                     third_party/quickfix-patches/** -text
```

`.gitattributes` обязателен. Без него checkout на Windows с `core.autocrlf=true` переведёт патчи в CRLF. Тогда не
совпадут суммы, и проверка упадёт - fail-fast, а не тихая порча, но сборка на Windows будет невозможна.

## 3. Механизм

```cmake
find_package(Git REQUIRED)
FetchContent_Declare(quickfix
  URL      "https://codeload.github.com/quickfix/quickfix/tar.gz/${FAULTHEX_QUICKFIX_COMMIT}"
  URL_HASH "SHA256=${FAULTHEX_QUICKFIX_SHA256}"
  PATCH_COMMAND "${CMAKE_COMMAND}" -DMODE=apply -DGIT=${GIT_EXECUTABLE}
                -DPATCH_DIR=${PROJECT_SOURCE_DIR}/third_party/quickfix-patches -DSOURCE_DIR=<SOURCE_DIR>
                -P ${PROJECT_SOURCE_DIR}/cmake/ApplyQuickfixPatches.cmake)
FetchContent_MakeAvailable(quickfix ...)
execute_process(COMMAND "${CMAKE_COMMAND}" -DMODE=verify -DPATCH_DIR=... -DSOURCE_DIR=${quickfix_SOURCE_DIR}
                -P ${PROJECT_SOURCE_DIR}/cmake/ApplyQuickfixPatches.cmake COMMAND_ERROR_IS_FATAL ANY)
```

`ApplyQuickfixPatches.cmake`:

1. Сверить SHA-256 `series` и каждого патча с `manifest.cmake`. Каталог не должен содержать `*.patch`, которых нет
   в `series`.
2. `MODE=apply`:
   - Если все изменяемые файлы совпадают с суммами «после» - сообщение «already patched, verified», выход.
   - Если все совпадают с суммами «до» - применить патчи по порядку: для каждого `git apply --check`, затем
     `git apply`. Переменная окружения `GIT_CEILING_DIRECTORIES` указывает на родителя `SOURCE_DIR`.
   - Иначе - `FATAL_ERROR` со списком расходящихся файлов.

   `GIT_CEILING_DIRECTORIES` нужна потому, что `_deps/quickfix-src` лежит внутри дерева сборки, которое обычно
   находится внутри рабочей копии FaultHex. Без неё `git apply` находит внешний репозиторий, считает пути от его
   корня и пропускает изменения вне текущего каталога. Это и есть silent skip. В `scripts/apply_patches.sh` этого комплекта та же
   защита сделана через `git init` в дереве исходников.
3. `MODE=verify` (на каждом configure, после `FetchContent_MakeAvailable`): все изменяемые файлы должны совпадать с
   суммами «после». Это ловит:
   - `FETCHCONTENT_SOURCE_DIR_QUICKFIX`: для локального каталога FetchContent не запускает `PATCH_COMMAND`;
   - ручную правку `_deps`;
   - частично применённый стек.

   Сознательный обход - отдельная опция `FAULTHEX_QUICKFIX_UNPATCHED=ON`. Она должна быть видна в `--version` и
   запрещена в release-сборке.

Почему суммы файлов, а не всего дерева: стек меняет 13 файлов. Полный хэш дерева в CMake ломается от служебных
файлов, которые QuickFIX сам пишет в исходники при configure. На Linux это `src/C++/Allocator.h`, `config.h`,
`include/quickfix/*`: `cmake/QuickfixPlatformSettings.cmake` и `QUICKFIX_HEADERS_COPY`. В пакете сумма всего
дерева проверяется до сборки.

## 4. Видимость в продукте

- `faulthex --version` печатает строку `quickfix-patches <sha256 series> 0001..0006` рядом с pin QuickFIX.
- Тест `cli.version_reports_pins` дополняется регулярным выражением на эту строку. Сейчас тест проверяет только
  `quickfix       2ce8a606...`. При патченой сборке он проходит, но по его выводу собранный код нельзя отличить
  от upstream.
- Journal и evidence-бандл FaultHex получают то же поле, чтобы по артефактам прогона было видно, с каким
  QuickFIX он выполнен.
- `docs/adr/0001-m0-dependencies.md` дополняется: зачем нужен patch stack, кто его владелец, как он удаляется.

## 5. Санитайзеры и CI

- `tests/data/ubsan-ignorelist.txt` (`[vptr] src:*quickfix-src/*`) остаётся без изменений. Патчи не исправляют
  QF-02a/b. Ignorelist сопоставляет путь, поэтому патченое дерево должно оставаться в каталоге `quickfix-src`;
  FetchContent так и делает.
- Новый информационный CI-job: `clang-asan-ubsan` без ignorelist с recover. Он ничего не блокирует и показывает,
  сохраняется ли QF-02. Ignorelist можно будет убрать только по его результату.
- TSan-job: integration-бинарник под TSan с отчётом по ID (QF-01a должен исчезнуть, QF-01b/c/d ожидаются). До
  решения по QF-01b/c/d - не блокирующий, с порогом «нет новых мест» относительно сохранённого списка.
- Существующие gates (`FAULTHEX_WERROR`, explicit `vptr`, `-fno-sanitize-recover=undefined`) не ослабляются.

## 6. Критерии удаления

| Патч | Удалить, когда | Как проверить |
|---|---|---|
| 0001 | Новый pin QuickFIX вызывает `onStop()` после `thread_join` в `Acceptor::stop` (PR #740 или эквивалент) | `repro_qf01a`, `r3_stop_early`, `repro_qf07` на новом pin без патча; TSan без отчётов `SocketAcceptor.cpp` onStart/onStop |
| 0002 | Upstream принял настройку адреса bind для acceptor-а (возможно, под другим именем) **или** FaultHex обеспечивает loopback без QuickFIX (собственный transport, network namespace на всех платформах) | `config_validation`, `r6_loopback`; при смене имени - миграция конфигурации FaultHex |
| 0003 | Upstream закрывает сокет на ошибке `bind`/`listen` **и** сохраняет код ошибки. Часть `SO_EXCLUSIVEADDRUSE` - отдельное решение: оставить, пока FaultHex поддерживает Windows, если upstream её не примет | `r7_second_bind`, `partial_init` |
| 0004 | Upstream освобождает listener-ы на всех путях ошибки `onInitialize` в обоих acceptor-ах; для части про владение в accept-потоке - вместе с 0001 | `partial_init`, `partial_init_exception`, `repro_qf07` |
| 0005 | Upstream перестаёт закрывать listener-ы мимо `SocketMonitor` | `double_close` |
| 0006 | Upstream перестаёт слушать `INADDR_ANY` в `socket_createpair` на Windows | `repro_qf03` (запросы bind) на Windows |

Общее правило: патч удаляется вместе с повышением pin. Проверка - полный план пакета на новом pin без этого патча.
Если при обновлении pin патч перестаёт применяться, это fail-fast. Патч тогда либо переносится вручную с
повторным ревью, либо удаляется по критерию выше. Тихо пропускать его нельзя.

## 7. Порядок внедрения (после отдельного решения)

1. Linux-прогон пакета: вердикт по матрице, по QF-02 и по TSan. Выполнен: `linux_verification.md` (CONDITIONAL GO;
   условия в разделе 11.1 там же).
2. Перенос патчей и скрипта в ветку FaultHex. Ветку `main` и опубликованный тег не менять.
3. CI: существующие presets плюс информационные jobs из раздела 5.
4. Изменения конфигурации FaultHex: `SocketAcceptAddress=127.0.0.1` в `session_config.cpp`. Для Windows-версии
   ещё и `SocketReuseAddress=N`.
   Регрессионный тест QF-06 переносится в усиленном виде (точный код `EADDRINUSE`/`WSAEADDRINUSE`).
5. Обновление ADR и `--version`.
