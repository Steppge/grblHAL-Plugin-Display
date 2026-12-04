// App slots, see app_slots.h

#include <Arduino.h>
#include <esp_ota_ops.h>
#include <esp_image_format.h>
#include <esp_app_desc.h>
#include <sdkconfig.h>
#include "app_slots.h"
#include "ui.h"

// The image header of this firmware with its own project name. The framework has a weak one with the name
// "arduino-lib-builder"; this one replaces it. Same fields as esp_app_desc.c of the IDF.
extern "C" const __attribute__((section(".rodata_desc"))) esp_app_desc_t esp_app_desc = {
    .magic_word = ESP_APP_DESC_MAGIC_WORD,
    .secure_version = 0,
    .reserv1 = { 0, 0 },
    .version = DISPLAY_VERSION,
    .project_name = APP_NAME,
    .time = __TIME__,
    .date = __DATE__,
    .idf_ver = IDF_VER,
    .app_elf_sha256 = { 0 },
    .min_efuse_blk_rev_full = CONFIG_ESP_EFUSE_BLOCK_REV_MIN_FULL,
    .max_efuse_blk_rev_full = CONFIG_ESP_EFUSE_BLOCK_REV_MAX_FULL,
    .mmu_page_size = 31 - __builtin_clz(CONFIG_MMU_PAGE_SIZE),
    .reserv3 = { 0, 0, 0 },
    .reserv2 = { 0 },
};

// image header (24 bytes) + first segment header (8 bytes), then esp_app_desc_t
#define DESC_OFS        (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t))

static bool other_is_deck = false;

static const esp_partition_t *other_slot (void)
{
    return esp_ota_get_next_update_partition(esp_ota_get_running_partition());
}

// image complete and its checksum right (reads the whole slot, about a second)
static bool image_ok (const esp_partition_t *p)
{
    esp_partition_pos_t pos = { p->address, p->size };
    esp_image_metadata_t data;
    return esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &data) == ESP_OK;
}

static bool other_desc (esp_app_desc_t *d)
{
    const esp_partition_t *p = other_slot();
    return p && esp_ota_get_partition_description(p, d) == ESP_OK;
}

void app_slots_begin (void)
{
    esp_app_desc_t d;
    other_is_deck = other_desc(&d) && !strcmp(d.project_name, APP_OTHER_NAME);
}

bool app_other_deck (void)
{
    return other_is_deck;
}

bool app_switch (bool force)
{
    const esp_partition_t *p = other_slot();
    esp_app_desc_t d;

    if(!p || !other_desc(&d)) {
        Serial.println("app: no firmware in the other slot");
        return false;
    }
    if(strcmp(d.project_name, APP_OTHER_NAME) && !force) {
        Serial.printf("app: the other slot holds '%s', not '%s' (\"app switch force\" starts it anyway)\n",
                      d.project_name, APP_OTHER_NAME);
        return false;
    }
    esp_err_t err = esp_ota_set_boot_partition(p);     // checks the image as well
    if(err != ESP_OK) {
        Serial.printf("app: cannot start %s: %s\n", p->label, esp_err_to_name(err));
        return false;
    }
    Serial.printf("app: restart into %s (%s %s)\n", p->label, d.project_name, d.version);
    Serial.flush();
    delay(100);
    esp_restart();
    return true;
}

void app_console (const char *arg)
{
    if(!strcmp(arg, "switch") || !strcmp(arg, "switch force")) {
        app_switch(!strcmp(arg, "switch force"));
        return;
    }

    const esp_partition_t *run = esp_ota_get_running_partition(), *boot = esp_ota_get_boot_partition();
    const esp_app_desc_t *me = esp_app_get_description();
    Serial.printf("app: running %s at 0x%06lx: %s %s, built %s %s\n", run->label, (unsigned long)run->address,
                  me->project_name, me->version, me->date, me->time);

    const esp_partition_t *p = other_slot();
    esp_app_desc_t d;
    if(!p)
        Serial.println("app: no other app slot");
    else if(!other_desc(&d))
        Serial.printf("app: other %s at 0x%06lx: empty\n", p->label, (unsigned long)p->address);
    else
        Serial.printf("app: other %s at 0x%06lx: %s %s, built %s %s, image %s%s\n", p->label, (unsigned long)p->address,
                      d.project_name, d.version, d.date, d.time, image_ok(p) ? "valid" : "INVALID",
                      strcmp(d.project_name, APP_OTHER_NAME) ? " (not the Big-Deck firmware)" : "");
    if(boot && boot != run)
        Serial.printf("app: next start from %s\n", boot->label);
}

bool app_image_ok (const uint8_t *head, size_t n, const char **why)
{
    static const char *const no_deck = "the other app slot holds the Big-Deck: update this firmware over USB";
    if(!other_is_deck)
        return true;
    if(n < DESC_OFS + sizeof(esp_app_desc_t) || head[0] != ESP_IMAGE_HEADER_MAGIC) {
        *why = "not a firmware image";
        return false;
    }
    esp_app_desc_t d;
    memcpy(&d, head + DESC_OFS, sizeof(d));
    d.project_name[sizeof(d.project_name) - 1] = '\0';
    if(d.magic_word == ESP_APP_DESC_MAGIC_WORD && !strcmp(d.project_name, APP_OTHER_NAME))
        return true;            // a new Big-Deck: into its own slot
    *why = no_deck;
    return false;
}

// wlan.cpp: the upload page and ArduinoOTA write to the other slot as well
bool wifi_update_image_ok (const uint8_t *head, size_t n, const char **why)
{
    return app_image_ok(head, n, why);
}

bool wifi_ota_allowed (void)
{
    return !other_is_deck;      // ArduinoOTA shows no header first: not over a Big-Deck
}
