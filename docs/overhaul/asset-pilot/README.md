# Образец конвейера для «Сланцевой бухты»

Локальный прототип ресурсов. Преобразованные текстуры для асфальта и каменной поверхности, отдельный оригинальный проп. Его PNG — визуальная проверка экспорта в Blender, без запуска игрового движка. Текстуры CC0 можно применять к дорогам и отступам стен; они поставляются отдельно от GLB пропа.

| Артефакт | Содержимое и проверка |
|---|---|
| [materials/](materials/) · [манифест](materials/materials.json) | Шесть KTX2 1024×1024, 11 mip levels, UASTC+Zstd. BaseColor sRGB, normal и ORM linear. Эталонные карты проверены KTX Tools v4.4.2. Во временной рабочей папке каждый из 6 файлов также транскодирован в BC7, ASTC 4×4 и ETC2 RGBA: 18 валидных файлов, включая сохранение transfer и всех уровней. В архив входит универсальный набор. |
| [LOD0](tide-gauge/tide_gauge_lod0.glb) · [LOD1](tide-gauge/tide_gauge_lod1.glb) · [коллизии](tide-gauge/tide_gauge_collision.glb) | 1992, 168 и 48 треугольников соответственно. Коллизия — четыре простых бокса. Метры, ось +Y вверх, -Z север. Khronos glTF Validator 2.0.0-dev.3.10 выдал 0 ошибок и 0 предупреждений для каждого. |
| [Происхождение](sources.lock.json) · [манифест модели](tide-gauge/tide_gauge.json) | Ссылки на источники, лицензии и закреплённые SHA-256. Оригинальная модель создана процедурно для этого пилота, содержит только авторскую геометрию и численные параметры материалов. |
| [Визуальная проверка пропа](tide-gauge/tide_gauge_preview.png) | Осмотрены форма, ориентация, читаемость приборов и базовые материалы. |

Повторная обработка 6 KTX2, трёх GLB и обоих runtime манифестов на этой машине дала побайтно одинаковый результат. Превью не включалось в проверку воспроизводимости. Качество GPU-кодеков на целевом железе, производительность загрузки и игровой packaging остаются отдельным этапом. Полноценный bundle cooker, LOD интеграция с движком и выпуск публичной игры описаны в [плане](../03-assets-and-world.md).

## Повторить обработку

Нужны Python 3.12 с Pillow 13.0.0, Khronos KTX Software v4.4.2 (команда ktx), Blender 4.3.2. Из каталога этого прототипа:

```sh
python3 cook_materials.py --cache ./source-cache --out ./materials --fetch
blender -b -t 6 --python-exit-code 1 --python build_tide_gauge.py -- --out ./tide-gauge --preview
```

Опция `--fetch` скачивает только закреплённые CC0 источники и не принимает изменившиеся хеши. Без неё скрипт работает из заранее заполненного cache. Исходные архивы и исполняемые инструменты не входят в пакет. Для выпуска проекта уточнить authoring license исходного процедурного prop. [KTX Software v4.4.2](https://github.com/KhronosGroup/KTX-Software/releases/tag/v4.4.2) · [Khronos Validator](https://github.com/KhronosGroup/glTF-Validator)

Данные материала Asphalt 012 предоставлены ambientCG, Rock Face — Poly Haven, фотограф Greg Zaal, обработка Dario Barresi. Карты обработаны для проекта и остаются под CC0 1.0; исходные notices доступны по ссылкам. [ambientCG](https://docs.ambientcg.com/license/) · [Poly Haven](https://polyhaven.com/a/rock_face) · [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/)
