/* Kilo68k document identity, line-ending model and serializer (FIO-SAVE I1).
 * BSD-2-Clause; see LICENSE. Specification: FIO-SAVE-S1-R2 §11. */
#include <stddef.h>
#include "docid.h"

static struct docid doc;
static struct editor_doc_state row_state;

static void publish(struct editor *e) {
    row_state.name = doc.name;
    row_state.origin = (uint8_t)doc.origin;
    if (e) editor_set_doc_state(e, &row_state);
}

static void set_name(const char *path) {
    uint32_t i = 0;
    if (path)
        while (path[i] && i < DOC_NAME_MAX) {
            doc.name[i] = path[i];
            ++i;
        }
    doc.name[i] = '\0';
}

void docid_reset(struct editor *e) {
    doc.name[0] = '\0';
    doc.eol = DOC_EOL_LF;
    doc.origin = DOC_NEW;
    row_state.writes_blocked = 0;
    publish(e);
}

const struct docid *docid_get(void) { return &doc; }

enum doc_eol docid_classify(uint32_t lf, uint32_t crlf, uint32_t cr) {
    unsigned int kinds = (lf != 0) + (crlf != 0) + (cr != 0);
    if (kinds == 0) return DOC_EOL_NONE;
    if (kinds > 1) return DOC_EOL_MIXED;
    return lf ? DOC_EOL_LF : crlf ? DOC_EOL_CRLF : DOC_EOL_CR;
}

void docid_commit_open(struct editor *e, const char *path, enum doc_eol eol) {
    set_name(path);
    doc.eol = eol;
    doc.origin = DOC_OPENED;
    publish(e);
}

void docid_commit_save(struct editor *e, const char *path, enum doc_eol eol_used) {
    set_name(path);
    /* NONE stays NONE only when no line ending was written. */
    doc.eol = (editor_lf_count(e) == 0 && doc.eol == DOC_EOL_NONE) ? DOC_EOL_NONE : eol_used;
    doc.origin = DOC_SAVED;
    editor_mark_clean(e);
    publish(e);
}

int docid_saved_and_clean(const struct editor *e) {
    return doc.origin == DOC_SAVED && !e->dirty;
}

void docid_set_writes_blocked(int blocked) { row_state.writes_blocked = blocked ? 1U : 0U; }

enum doc_eol docid_save_format(enum doc_eol eol) {
    if (eol == DOC_EOL_NONE) return DOC_EOL_LF;
    return eol;
}

const char *docid_eol_text(enum doc_eol eol) {
    switch (eol) {
    case DOC_EOL_LF: return "LF";
    case DOC_EOL_CRLF: return "CRLF";
    case DOC_EOL_CR: return "CR";
    case DOC_EOL_MIXED: return "MIXED";
    case DOC_EOL_NONE: return "NONE";
    }
    return "?";
}

uint32_t docser_length(const struct editor *e, enum doc_eol eol_used) {
    uint32_t n = editor_length(e);
    if (eol_used == DOC_EOL_CRLF) n += editor_lf_count(e);
    return n;
}

void docser_init(struct docser *s, const struct editor *e, enum doc_eol eol_used) {
    editor_spans(e, s->span, s->len);
    s->idx = 0;
    s->off = 0;
    s->eol = eol_used;
    s->pending_lf = 0;
}

uint32_t docser_next(struct docser *s, unsigned char *out, uint32_t max) {
    uint32_t n = 0;
    while (n < max) {
        unsigned char c;
        if (s->pending_lf) { out[n++] = '\n'; s->pending_lf = 0; continue; }
        if (s->idx == 2U) break;
        if (s->off == s->len[s->idx]) { ++s->idx; s->off = 0; continue; }
        c = (unsigned char)s->span[s->idx][s->off++];
        if (c != '\n') out[n++] = c;
        else if (s->eol == DOC_EOL_CR) out[n++] = '\r';
        else if (s->eol == DOC_EOL_CRLF) { out[n++] = '\r'; s->pending_lf = 1; }
        else out[n++] = '\n';
    }
    return n;
}
