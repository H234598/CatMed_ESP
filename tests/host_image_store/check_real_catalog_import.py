#!/usr/bin/env python3
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory(prefix="ki", dir=os.environ.get("TMPDIR") or None) as directory:
    TMP = Path(directory)
    STUBS = TMP / "stubs"
    STUBS.mkdir(mode=0o700)
    (STUBS / "freertos").mkdir()
    (STUBS / "lvgl.h").write_text("typedef struct lv_obj_t lv_obj_t;\n")
    (STUBS / "esp_err.h").write_text("""#ifndef ESP_ERR_H
#define ESP_ERR_H
typedef int esp_err_t;
#define ESP_OK 0
const char *esp_err_to_name(esp_err_t);
#endif
""".replace("\n+", "\n"))
    (STUBS / "esp_littlefs.h").write_text("""#include <stddef.h>
#include "esp_err.h"
typedef struct { const char *base_path; const char *partition_label; int format_if_mount_failed; int read_only; int dont_mount; int grow_on_mount; } esp_vfs_littlefs_conf_t;
esp_err_t esp_vfs_littlefs_register(const esp_vfs_littlefs_conf_t *);
esp_err_t esp_vfs_littlefs_unregister(const char *);
esp_err_t esp_littlefs_info(const char *, size_t *, size_t *);
""".replace("\n+", "\n"))
    (STUBS / "esp_log.h").write_text("#define ESP_LOGW(tag, ...) ((void)(tag))\n")
    (STUBS / "esp_partition.h").write_text("""#include <stdint.h>
#include <stddef.h>
typedef struct { size_t size; } esp_partition_t;
#define ESP_PARTITION_TYPE_DATA 1
#define ESP_PARTITION_SUBTYPE_DATA_LITTLEFS 0x83
const esp_partition_t *esp_partition_find_first(int,int,const char *);
""")
    (STUBS / "esp_random.h").write_text("#include <stdint.h>\nuint32_t esp_random(void);\n")
    (STUBS / "freertos/FreeRTOS.h").write_text("typedef int BaseType_t;\n#define pdTRUE 1\n#define portMAX_DELAY 0x7fffffff\n")
    (STUBS / "freertos/semphr.h").write_text("typedef void *SemaphoreHandle_t;\nSemaphoreHandle_t xSemaphoreCreateMutex(void);\nint xSemaphoreTake(SemaphoreHandle_t, int);\nint xSemaphoreGive(SemaphoreHandle_t);\n")

    store = (ROOT / "firmware/components/katmed_images/katmed_image_store_idf.c").read_text()
    mount_definition = '#define STORE_MOUNT_POINT "/katmed"'
    if store.count(mount_definition) != 1:
        raise SystemExit("test needs the single production image mount definition")
    source = "#define _POSIX_C_SOURCE 200809L\n" + store.replace(mount_definition, '#define STORE_MOUNT_POINT "ke"')
    (TMP / "store.c").write_text(source)

    image_dir = ROOT / "assets/generated/c3_240x240"
    images = sorted(image_dir.glob("*.jpg"))[:2]
    if len(images) != 2:
        raise SystemExit("need two checked-in generated C3 JPEG fixtures")

    compiler = shutil.which("cc")
    if compiler is None:
        raise SystemExit("need a C compiler called cc in PATH")
    binary = TMP / "check"
    # The resolved compiler receives fixed flags and checked-in sources without a shell.
    subprocess.run([  # nosec B603
        str(Path(compiler).resolve(strict=True)), "-std=c11", "-Wall", "-Wextra", "-Werror",
        f"-I{STUBS}",
        f"-I{ROOT / 'firmware/components/katmed_security/include'}",
        f"-I{ROOT / 'firmware/components/katmed_images'}",
        f"-I{ROOT / 'firmware/components/katmed_images/include'}",
        f"-I{ROOT / 'firmware/components/katmed_core/include'}",
        str(TMP / "store.c"),
        str(ROOT / "firmware/components/katmed_images/katmed_images_idf.c"),
        str(ROOT / "firmware/components/katmed_images/katmed_image_store_cleanup.c"),
        str(ROOT / "tests/host_image_store/test_real_catalog_import.c"),
        "-Wl,--wrap=opendir", "-Wl,--wrap=readdir", "-Wl,--wrap=closedir", "-Wl,--wrap=unlink",
        "-Wl,--wrap=fclose", "-Wl,--wrap=fseek",
        "-o", str(binary),
    ], check=True)
    # The test runs its own newly compiled fixture against checked-in images.
    subprocess.run(  # nosec B603
        [str(binary), str(images[0]), str(images[1])], cwd=TMP, check=True,
    )
