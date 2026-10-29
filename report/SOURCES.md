# Источники и примеры оформления

Просмотрено 28.10.2026. Чужие исходники и PDF не включены в проект.
Репозитории использованы для изучения структуры и оформления; текст, схемы,
код и результаты измерений из них не копировались.

## Примеры РПЗ ИУ7

### Калашков П. А., 2023 — статический HTTP-сервер

- Репозиторий: https://github.com/kalashkovpaul/bmstu-cn-cw
- Просмотренная версия: `066b5dba85e890e0c43a2ca89e7242c43103309b`.
- [Преамбула](https://github.com/kalashkovpaul/bmstu-cn-cw/blob/066b5dba85e890e0c43a2ca89e7242c43103309b/docs/preambule.tex)
- [Основной файл](https://github.com/kalashkovpaul/bmstu-cn-cw/blob/066b5dba85e890e0c43a2ca89e7242c43103309b/docs/main.tex)
- [Титульный лист](https://github.com/kalashkovpaul/bmstu-cn-cw/blob/066b5dba85e890e0c43a2ca89e7242c43103309b/docs/00-title.tex)
- Содержательные файлы: `docs/10-analysis.tex`, `docs/20-design.tex`,
  `docs/30-technology.tex`, `docs/40-research.tex`.

Взяты как ориентир: состав четырёх основных частей, сведения на титульном
листе, раздельные tex-файлы. У работы совпадает архитектурный вариант:
thread pool + pselect. Её объяснения механизмов и результаты сравнения с Nginx
не используются как доказательства для нашего приложения.

В шаблоне: 14 пт, Times New Roman через XeLaTeX, абзац 1,25 см,
поля 30/10/20/20 мм. У нас правое поле 15 мм, pdfLaTeX и свободная Tempora.
Пакеты minted, локальные абсолютные пути и многоуровневые переопределения
заголовков не перенесены: для небольшой РПЗ они не нужны.

### oolonge — статический HTTP-сервер, thread pool + kqueue

- Репозиторий: https://github.com/oolonge/bmstu-networks-coursework
- Просмотренная версия: `4a493c6b074d5191d3debd1733c32eee5e7f5055`.
- [Класс оформления](https://github.com/oolonge/bmstu-networks-coursework/blob/4a493c6b074d5191d3debd1733c32eee5e7f5055/report/bmstu/bmstu.cls)
- [Основной файл](https://github.com/oolonge/bmstu-networks-coursework/blob/4a493c6b074d5191d3debd1733c32eee5e7f5055/report/report/main.tex)
- Файлы: `report/report/parts/00-packages.tex`, `03-analytical.tex`,
  `06-research.tex`.

Ориентиры: разделение структуры, разработки и исследования; выделение числа
соединений, суммарной и индивидуальной скорости. Показатели чужого сервера
не перенесены. В комментарии к `bmstu.cls` прямо отмечено, что поле 10 мм
не соответствует ГОСТ 7.32–2017. Сам класс и его вспомогательные пакеты
не скопированы: используется стандартный `extreport`.

### Проверенный, но не использованный как образец РПЗ

https://github.com/denis96z/iu7-http-static-server — просмотрено дерево
ветки `master`; исходников РПЗ в нём не найдено. Код не заимствован.

## Нормативные и технические источники

- ГОСТ 7.32–2017, «Отчёт о научно-исследовательской работе. Структура и
  правила оформления»: https://docs.cntd.ru/document/1200157208
- RFC 9110, HTTP Semantics: https://www.rfc-editor.org/rfc/rfc9110.html
- RFC 9112, HTTP/1.1: https://www.rfc-editor.org/rfc/rfc9112.html
- Linux man-pages: `select(2)`, `accept(2)`, `sendfile(2)`, `open(2)`,
  `pthreads(7)` и `flockfile(3)` на https://man7.org/linux/man-pages/

Ссылки на технические источники нужны для проверки описания протокола и
системных вызовов. Основание для фактов о конкретном приложении — исходники
`code/src`, тесты `code/tests` и фактические результаты запусков, записанные
в `docs/WORKLOG.md`.

## Собственные экспериментальные данные

Нагрузочное исследование выполнено 29.10.2026 на этом сервере.
Параметры стенда, SHA-256 исполняемого файла, исходные поклиентные CSV и
сводка сохранены в
[`code/tests/results/2026-10-29`](../code/tests/results/2026-10-29/README.md).
Таблицы и координаты графика РПЗ формируются из этих CSV сценарием
`code/tests/summarize-load.py`; график строится в TikZ и сохраняется отдельным
PDF. Чужие экспериментальные данные не использованы.
