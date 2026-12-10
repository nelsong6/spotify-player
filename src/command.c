// The app's commands, actions and their targets (command.rs).
#include "command.h"

#include "tomlc17.h"
#include "yyjson.h"

DECL_DESCRIBE_CHOICE(spt_action, SPT_ACTIONS);
DECL_DESCRIBE_CHOICE(spt_action_target, SPT_ACTION_TARGETS);

#define SPT_COMMAND_NAME_(id, name, desc) STR(name),
static const str command_names[] = {SPT_COMMANDS(SPT_COMMAND_NAME_)};
#undef SPT_COMMAND_NAME_

#define SPT_COMMAND_DESC_(id, name, desc) STR(desc),
static const str command_descs[] = {SPT_COMMANDS(SPT_COMMAND_DESC_)};
#undef SPT_COMMAND_DESC_

static bool has_duration_value(enum spt_command_kind kind) {
    return kind == spt_command_seek_forward || kind == spt_command_seek_backward;
}

bool spt_command_eq(struct spt_command a, struct spt_command b) {
    return spt_command_compare(a, b) == 0;
}

int spt_command_compare(struct spt_command a, struct spt_command b) {
    if (a.kind != b.kind) return a.kind < b.kind ? -1 : 1;
    if (a.kind == spt_command_volume_change && a.offset != b.offset) return a.offset < b.offset ? -1 : 1;
    if (has_duration_value(a.kind)) {
        if (a.has_duration != b.has_duration) return a.has_duration ? 1 : -1;
        if (a.has_duration && a.duration != b.duration) return a.duration < b.duration ? -1 : 1;
    }
    return 0;
}

str spt_command_name(enum spt_command_kind kind) {
    return kind < spt_command_count ? command_names[kind] : STR("None");
}

void spt_command_debug(struct buf *out, struct spt_command c) {
    buf_put(out, spt_command_name(c.kind));
    if (c.kind == spt_command_volume_change) {
        buf_format(out, " { offset: %d }", (int)c.offset);
    } else if (has_duration_value(c.kind)) {
        if (c.has_duration) {
            buf_format(out, " { duration: Some(%u) }", (unsigned)c.duration);
        } else {
            buf_put(out, STR(" { duration: None }"));
        }
    }
}

void spt_command_desc(struct buf *out, struct spt_command c) {
    unsigned duration = c.has_duration ? c.duration : 5;
    if (c.kind == spt_command_volume_change) {
        buf_format(out, "change playback volume by %d", (int)c.offset);
    } else if (c.kind == spt_command_seek_forward) {
        buf_format(out, "seek forward by %us", duration);
    } else if (c.kind == spt_command_seek_backward) {
        buf_format(out, "seek backward by %us", duration);
    } else {
        buf_put(out, c.kind < spt_command_count ? command_descs[c.kind] : command_descs[0]);
    }
}

bool spt_command_from_name(str name, struct spt_command *out) {
    for (size_t i = 0; i < spt_command_count; i++) {
        if (str_eq(command_names[i], name)) {
            *out = (struct spt_command){.kind = (enum spt_command_kind)i};
            return true;
        }
    }
    return false;
}

str spt_action_name(enum spt_action action) {
    if ((size_t)action >= spt_action_decl.word_count) return STR("");
    return spt_action_decl.words[action];
}

// --- Reading a command ------------------------------------------------------------------------------
//
// serde's externally tagged enum: a unit variant is its name as a string; a struct variant is a
// table (an object) with the variant's name as its one key and its fields as the value.

static const char expected_variants[] = "`None`, `NextTrack`, `PreviousTrack`, ...";

static void unknown_variant(struct error *err, str name) {
    error_set(err, "unknown variant `%.*s`, expected one of %s", (int)name.len, name.ptr, expected_variants);
}

// The command named name, given whether a value came with it; false with err set when there's no
// such command or the value doesn't fit its kind.
static bool command_named(str name, bool with_value, struct spt_command *out, struct error *err) {
    if (!spt_command_from_name(name, out)) {
        unknown_variant(err, name);
        return false;
    }
    bool takes_value = out->kind == spt_command_volume_change || has_duration_value(out->kind);
    if (takes_value && !with_value) {
        error_set(err, "invalid type: unit variant, expected struct variant");
        return false;
    }
    if (!takes_value && with_value) {
        error_set(err, "invalid type: map, expected unit variant Command::%.*s", (int)name.len, name.ptr);
        return false;
    }
    return true;
}

// A struct variant's one field, found or not: offset (an i32, which must be there) or duration (a
// u16, which may be left out).
static bool command_field(struct spt_command *c, bool found, bool is_int, int64_t n, struct error *err) {
    if (c->kind == spt_command_volume_change) {
        if (!found) {
            error_set(err, "missing field `offset`");
            return false;
        }
        if (!is_int) {
            error_set(err, "invalid type: expected i32");
            return false;
        }
        if (n < INT32_MIN || n > INT32_MAX) {
            error_set(err, "invalid value: integer `%lld`, expected i32", (long long)n);
            return false;
        }
        c->offset = (int32_t)n;
        return true;
    }
    if (!found) return true;
    if (!is_int) {
        error_set(err, "invalid type: expected u16");
        return false;
    }
    if (n < 0 || n > UINT16_MAX) {
        error_set(err, "invalid value: integer `%lld`, expected u16", (long long)n);
        return false;
    }
    c->has_duration = true;
    c->duration = (uint16_t)n;
    return true;
}

static str field_key(enum spt_command_kind kind) {
    return kind == spt_command_volume_change ? STR("offset") : STR("duration");
}

// The TOML hook: a message in err starts with where in the file, as decl's own do.
STATUS static enum status command_read_toml(void *value, const toml_datum_t *d, struct allocator *a,
                                            struct error *err) {
    (void)a;
    struct spt_command *c = value;
    *c = (struct spt_command){0};
    struct error why;
    bool ok = false;
    if (d->type == TOML_STRING) {
        ok = command_named((str){d->u.str.ptr, (size_t)d->u.str.len}, false, c, &why);
    } else if (d->type == TOML_TABLE && d->u.tab.size == 1) {
        str name = {d->u.tab.key[0], (size_t)d->u.tab.len[0]};
        const toml_datum_t *fields = &d->u.tab.value[0];
        ok = command_named(name, true, c, &why);
        if (ok && fields->type != TOML_TABLE) {
            error_set(&why, "invalid type: expected struct variant");
            ok = false;
        }
        if (ok) {
            str key = field_key(c->kind);
            const toml_datum_t *found = nullptr;
            for (int32_t i = 0; i < fields->u.tab.size; i++) {
                if (str_eq((str){fields->u.tab.key[i], (size_t)fields->u.tab.len[i]}, key)) {
                    found = &fields->u.tab.value[i];
                }
            }
            bool is_int = found != nullptr && found->type == TOML_INT64;
            ok = command_field(c, found != nullptr, is_int, is_int ? found->u.int64 : 0, &why);
        }
    } else if (d->type == TOML_TABLE) {
        error_set(&why, "wrong number of keys: expected 1, found %d", (int)d->u.tab.size);
    } else {
        error_set(&why, "invalid type: expected enum Command");
    }
    if (ok) return status_ok;
    error_set(err, "TOML parse error at line %d, column %d\n%s", d->lineno > 0 ? d->lineno : 1,
              d->colno > 0 ? d->colno : 1, why.text);
    return status_failed;
}

STATUS static enum status command_read_json(void *value, struct yyjson_val *json, struct allocator *a,
                                            struct error *err) {
    (void)a;
    struct spt_command *c = value;
    *c = (struct spt_command){0};
    if (yyjson_is_str(json)) {
        return command_named((str){yyjson_get_str(json), yyjson_get_len(json)}, false, c, err) ? status_ok
                                                                                               : status_failed;
    }
    if (!yyjson_is_obj(json) || yyjson_obj_size(json) != 1) {
        error_set(err, "invalid type: expected enum Command");
        return status_failed;
    }
    yyjson_obj_iter it = yyjson_obj_iter_with(json);
    yyjson_val *key = yyjson_obj_iter_next(&it);
    yyjson_val *fields = yyjson_obj_iter_get_val(key);
    if (!command_named((str){yyjson_get_str(key), yyjson_get_len(key)}, true, c, err)) return status_failed;
    if (!yyjson_is_obj(fields)) {
        error_set(err, "invalid type: expected struct variant");
        return status_failed;
    }
    str name = field_key(c->kind);
    yyjson_val *found = yyjson_obj_getn(fields, name.ptr, name.len);
    bool is_int = yyjson_is_int(found) && (yyjson_is_sint(found) || yyjson_get_uint(found) <= INT64_MAX);
    return command_field(c, found != nullptr, is_int, is_int ? yyjson_get_sint(found) : 0, err) ? status_ok
                                                                                               : status_failed;
}

static void command_write_json(const void *value, struct decl_json_writer *w) {
    const struct spt_command *c = value;
    str name = spt_command_name(c->kind);
    if (c->kind == spt_command_volume_change) {
        decl_json_object_begin(w);
        decl_json_key(w, name);
        decl_json_object_begin(w);
        decl_json_key(w, STR("offset"));
        decl_json_i64(w, c->offset);
        decl_json_object_end(w);
        decl_json_object_end(w);
    } else if (has_duration_value(c->kind)) {
        decl_json_object_begin(w);
        decl_json_key(w, name);
        decl_json_object_begin(w);
        decl_json_key(w, STR("duration"));
        if (c->has_duration) {
            decl_json_u64(w, c->duration);
        } else {
            decl_json_null(w);
        }
        decl_json_object_end(w);
        decl_json_object_end(w);
    } else {
        decl_json_string(w, name);
    }
}

static void command_drop(void *value) {
    (void)value;
}

static bool command_is_empty(const void *value) {
    (void)value;
    return false;
}

const struct decl_type spt_command_decl = {
    .kind = decl_kind_custom,
    .size = sizeof(struct spt_command),
    .align = alignof(struct spt_command),
    .name = STR("enum Command"),
    .read_json = command_read_json,
    .write_json = command_write_json,
    .read_toml = command_read_toml,
    .drop = command_drop,
    .is_empty = command_is_empty,
};
