/**
* @file libtguy.c
 */

/** \mainpage
 * For API documentation see libtguy.h. \n
 * For implementation details see libtguy.c. \n
 * For example python CFFI see
 *  <a href='https://gist.github.com/Wirtos/b9e0554e807109e6be14b136a5e737f2'>libtguy_python</a>.
 */

#include <libtguy.h>

#include <math.h>
#include <assert.h>
#include <string.h>
#include <stdlib.h>
#include <limits.h>

#ifdef TGUY_USE_UTF8PROC
#include <utf8proc.h>
#elif defined TGUY_USE_WGRAPHEME
#include <wgrapheme.h>
#else
#define TGUY_NO_GRAPHEME
#endif

#define ignored_ (void)

#define TG_MAX(a, b) ((a) > (b) ? (a) : (b))
#define TG_MIN(a, b) ((a) < (b) ? (a) : (b))
#define TG_ALIGNOF(T) offsetof(struct { char c; T t; }, t)
#define TG_STRV_INIT(s) {s, sizeof(s) - 1}

/** Number of frames used to process the first element for the given spacing. */
#define TG_FIRST_ELEMENT_FRAMES_COUNT(spacing) \
    (((spacing) + 1) * 2)

/**
 * x - elem_index
 * b - first element's last frame (felf)
 * x^2 + bx - c = 0, where c is the frame
 * x^2 + bx = c
 */
#define TG_FIRST_FRAME_FOR_ELEMENT(felf, elem_index) \
    ((elem_index) * ((elem_index) + (felf)))

/** Number of animation frames needed to process the element at elem_index */
#define TG_ELEMENT_FRAMES_COUNT(felf, elem_index) \
    ((felf) + 1 + (2 * (elem_index)))

/**
 * our quadratic expression's discriminant
 * to solve for positive x (element_index) in quadratic expression:
 * b^2 - 4ac, where a is 1 and c is -frame
 * b^2 - 4(-c) -> b^2 + 4c
 */
#define TG_ELEM_INDEX_DISCR(felf, frame) \
    ((felf) * (felf) + 4 * (frame))

/**
 * x - element index
 * Solve for x:
 * x = sqrt(discr) / 2
 */
#define TG_GET_ELEM_INDEX_FROM_FRAME(felf, frame) \
     (((unsigned)sqrt(TG_ELEM_INDEX_DISCR(felf, frame)) - (felf)) / 2)

#define TG_W (sizeof(unsigned) * CHAR_BIT)

/**
 * all the other values for calculations are calculated in terms of TG_GET_ELEM_INDEX_FROM_FRAME
 * L - len, number of elements to process
 * S - number of initial spacing
 * felf = 2 * (S + 1) - 1
 * simplify TG_ELEM_INDEX_DISCR(felf, TG_FIRST_FRAME_FOR_ELEMENT(felf, L)) = 4(L + S)^2 + 4(L + S) + 1
 * W = sizeof(unsigned) * CHAR_BIT
 * U = UINT_MAX = 2^W - 1
 *
 * D_max <= U
 * M = (L + S)
 * 4M^2 + 4M + 1 <= U, thus (2M + 1)^2 <= U
 * Since W is even, floor(sqrt(U)) = 2^(W/2) - 1
 * M = ⌊(sqrt(U) - 1) / 2⌋ = (2^(W/2) - 2) / 2
 *
 */
#define TGUY_MAX_SPAN \
    (((1u << (TG_W / 2)) - 2) / 2)

#if defined(__STDC_VERSION__) &&  __STDC_VERSION__ >= 202311L
#include <stdckdint.h>
#define tg_ckd_add ckd_add
#define tg_ckd_mul ckd_mul
#else
static inline int tg_ckd_add(size_t *r, size_t a, size_t b) { return (*r = a + b), *r < a; }
static inline int tg_ckd_mul(size_t *r, size_t a, size_t b) { return (*r = a * b), a != 0 && *r / a != b; }
#endif


/* inplace variants */
static inline int tg_ckd_add_inpl(size_t *r, size_t b) { return tg_ckd_add(r, *r, b); }
static inline int tg_ckd_mul_inpl(size_t *r, size_t b) { return tg_ckd_mul(r, *r, b); }

/**
 * Array of TGStrViews
 */
typedef struct {
    TGStrView *data; /**< array of size len */
    size_t len; /**< length */
} TGStrViewArr;


#if defined(TGUY_USE_SPEED_OPT_MEMCPY) && TGUY_USE_SPEED_OPT_MEMCPY

#define X(n) case n: return memcpy(dst, src, n)

static inline void *tgstrv_memcpy(char *restrict dst, const char *restrict src, size_t len) {

    switch (len) {
        case 0: return dst;
        X(1);
        X(2);
        X(3);
        X(4);
        X(5);
        X(6);
        X(7);
        X(8);
        X(9);
        X(10);
        X(11);
        X(12);
        X(13);
        X(14);
        X(15);
        X(16);
        default: return memcpy(dst, src, len);
    }
}

#undef X

#else
#define tgstrv_memcpy memcpy
#endif



/**
 * @param[out] res  where to keep resulting TGStrView for str
 * @param str  string or NULL
 * @param len  str length or -1 if string is nul terminated
 * @return res or NULL if str is NULL
 */
static TGStrView *cstr2tgstrv_checked(TGStrView *res, const char *str, size_t len) {
    if (str == NULL) {
        res->str = "";
        res->len = 0;
    } else {
        res->str = str;
        res->len = (len == (size_t)-1) ? strlen(str) : len;
    }
    return res;
}

/* for callers with valid len */
static TGStrView *cstr2tgstrv(TGStrView *res, const char *str, size_t len) {
    res->str = str;
    res->len = len;
    return res;
}

static const TGStrView *sprite_view(TGStrView *res, const char *str, size_t len) {
    if (str == NULL) return NULL;
    return cstr2tgstrv(res, str, (len == (size_t)-1) ? strlen(str) : len);
}

/* copies src views into str_out and points dst views at the copied strings' memory in str_out */
static size_t strvarr_write_from_src(TGStrView *dst, char str_out[], const TGStrView src[], size_t len) {
    size_t off = 0;
    if (src == NULL) return 0;
    for (size_t i = 0; i < len; i++) {
        dst[i].len = src[i].len;
        dst[i].str = &str_out[off];
        tgstrv_memcpy(&str_out[off], src[i].str, src[i].len);
        off += src[i].len;
    }
    return off;
}

enum {
    TGUY_FLAG_OWNS_MEMORY = 1u << 0
};

/**
 * Struct to keep relevant TrashGuy data
 */
struct TrashGuyState {
    TGStrView sprite_right, /**< when facing right */
              sprite_left, /**< when facing left */
              sprite_can, /**< trash can sprite */
              sprite_space; /**< empty space sprite */
    TGStrViewArr text; /**< elements for TrashGuy to process, each one can contain one or more characters */
    TGStrViewArr arena; /**< array where we place current element */
    unsigned first_element_last_frame; /**< last frame index for the first element */
    unsigned cur_frame; /**< current frame set, initially UINT_MAX */
    unsigned max_frames; /**< number of frames animation takes to complete -> 0 <= frame < max_frames */
    unsigned pos;
    unsigned facing_right;
    unsigned element_index;
    unsigned flags;
    char *out_buf;
    size_t buf_size; /**< computed size of the buffer to store one frame as string representation */
    TGStrView views_mem[]; /**< array of allocated views which are later distributed among fields */
};

/**
 *  Returns first frame of sequence of frames involving the work with element_index of TrashGuyState::text. \n
 *  You can perceive this function as a parabola, where each x is element_index and y is returned frame (starts from 0): \n
 *  <code> frame = element_index<sup>2</sup> + TrashGuyState::first_element_last_frame * element_index </code> \n
 *  See <a href='https://www.desmos.com/calculator/6z0ewdyxpq'>this visualization</a>. \n
 *  For example: \n
 *      <code> (get_first_frame_for_element(3, i + 1) - get_first_frame_for_element(3, i)) </code> \n
 *  will yield number of frames needed to process i-th element if
 *   TrashGuyState::first_element_last_frame was 3. \n
 * @param felf  TrashGuyState::first_element_last_frame
 * @param element_index         index of text element in TrashGuyState::text[element_index]
 * @return                      first frame index for element_index
 */
static inline unsigned get_first_frame_for_element(unsigned felf, unsigned element_index) {
    return TG_FIRST_FRAME_FOR_ELEMENT(felf, element_index);
}


/**
 * Updates the arena when transitioning from the current frame to a new element and direction.
 * Clears the previous sprite and carried element, then clears or restores text elements as needed.
 * @param st            State whose current fields describe the previous frame
 * @param element_index Element being processed in the new frame
 * @param facing_right  Nonzero if the new frame faces right, otherwise left
 */
static inline void tguy_clear_field_delta(TrashGuyState *restrict st, unsigned element_index, unsigned facing_right) {
    TGStrViewArr arena = st->arena;
    const TGStrViewArr text = st->text;
    const TGStrView sprite_space = st->sprite_space;
    const size_t elems_off = arena.len - text.len;

    /* element wasn't present in the pile of elements if sprite was already "carrying" it while facing left */
    size_t off_curr_elem = element_index + !facing_right;
    size_t off_prev_elem = st->element_index + !st->facing_right;

    /* clear last sprite pos to space */
    arena.data[st->pos] = sprite_space;
    /* clear carried element if sprite wasn't beside the bin */
    if (!st->facing_right && st->pos != 1) {
        arena.data[st->pos - 1] = sprite_space;
    }

    if (off_prev_elem < off_curr_elem) {
        /* forward change, clear n elements starting from prev up to current offset */
        for (size_t i = off_prev_elem; i < off_curr_elem; i++) {
            arena.data[elems_off + i] = sprite_space;
        }
    } else if (off_prev_elem > off_curr_elem) {
        /* backward change, restore n elements from current up to prev offset */
        memcpy(&arena.data[elems_off + off_curr_elem], &text.data[off_curr_elem],
               sizeof(*arena.data) * (off_prev_elem - off_curr_elem));
    }
    /* otherwise no change needed other than clearing trashguy and carried item since element offsets are the same */
}


typedef struct {
    size_t state_size;
    size_t arena_size;
    size_t extra_mem_off;
    size_t buf_size;
} TGMemLayout;


static inline int input_values_valid(size_t len, unsigned spacing) {
    return len <= TGUY_MAX_SPAN && spacing <= TGUY_MAX_SPAN - len; /* check that L + S <= TGUY_MAX_SPAN */
}

/* Computes if buffer layout can be represented:
 * TrashGuyState | TGStrView[len] | TGStrView[arena_size] | preserved_data | out_frame_buf
 * */
static int calc_mem_layout(TGMemLayout *l, const TGStrView arr[], size_t len, unsigned spacing,
                           size_t sprite_space_len, size_t sprite_can_len, size_t sprite_right_len,
                           size_t sprite_left_len, int copy_strings) {
    int ovf = 0;
    size_t arena_size = 1 + 1 + spacing + len + 1; /* 3 additional places for: can, tguy sprite and NULL */
    size_t state_size = 0, copied_strs_len = 0, frame_buf_size = 1; /* 1 for nul terminator */
    size_t sprite_max = TG_MAX(sprite_left_len, sprite_right_len);
    size_t sprite_min = TG_MIN(sprite_left_len, sprite_right_len);
    /* offset to memory where we can store unaligned data like output string memory,
     * preserved input strings and sprites */
    size_t extra_mem_off = offsetof(TrashGuyState, views_mem) + sizeof(TGStrView) * (len + arena_size);
    if (!input_values_valid(len, spacing)) return 0;

    /* count additional memory needed for stored sprites and output frame string buffer
     * since both involve similar calculations we combine the two to avoid repetition*/

    for (size_t i = 0; i < len; i++) {
        const TGStrView *elem = &arr[i];
        /* for output buffer only larger one matters */
        ovf |= tg_ckd_add_inpl(&frame_buf_size, TG_MAX(elem->len, sprite_space_len));
        copied_strs_len += elem->len;
    }

    {
        size_t spacing_len = sprite_space_len;
        ovf |= tg_ckd_mul_inpl(&spacing_len, spacing);
        ovf |= tg_ckd_add_inpl(&frame_buf_size, spacing_len);
        ovf |= tg_ckd_add_inpl(&frame_buf_size, sprite_can_len);
        /* only one of two sprites can be visible in a frame, store larger one */
        ovf |= tg_ckd_add_inpl(&frame_buf_size, sprite_max);
    }

    ovf |= tg_ckd_add(&state_size, extra_mem_off, frame_buf_size);

    if (copy_strings) {
        /* already checked when constructing frame_buf, if it overflows here - ovf is already set,
         * note that space can't be assumed since spacing and text both can be of 0 len */
        copied_strs_len += sprite_can_len + sprite_max;
        ovf |= tg_ckd_add_inpl(&copied_strs_len, sprite_min);
        ovf |= tg_ckd_add_inpl(&copied_strs_len, sprite_space_len);
        ovf |= tg_ckd_add_inpl(&state_size, copied_strs_len);
    }

    *l = (TGMemLayout){state_size, arena_size, extra_mem_off, frame_buf_size};

    return !ovf;
}

TGErr tguy_init_arr_ex(void *buf, size_t buf_size, size_t *required_size, const TGStrView *arr, size_t len,
                        unsigned spacing, const TGStrView *sprite_space, const TGStrView *sprite_can,
                        const TGStrView *sprite_right, const TGStrView *sprite_left, int copy_strings) {

    static const TGStrView TGUY_SPRITE_RIGHT = TG_STRV_INIT("(> ^_^)>"), TGUY_SPRITE_LEFT = TG_STRV_INIT("<(^_^ <)"),
                           TGUY_SPRITE_CAN = TG_STRV_INIT("\xf0\x9f\x97\x91"), TGUY_SPRITE_SPACE = TG_STRV_INIT(" ");
    TGMemLayout layout;
    TrashGuyState *st;
    unsigned felf = TG_FIRST_ELEMENT_FRAMES_COUNT(spacing) - 1;
    int layout_valid;

    const TGStrView
        sv_right = sprite_right ? *sprite_right : TGUY_SPRITE_RIGHT,
        sv_left = sprite_left ? *sprite_left : TGUY_SPRITE_LEFT,
        sv_can = sprite_can ? *sprite_can : TGUY_SPRITE_CAN,
        sv_space = sprite_space ? *sprite_space : TGUY_SPRITE_SPACE;

    if (arr == NULL)
        len = 0;


    layout_valid = calc_mem_layout(&layout, arr, len, spacing, sv_space.len, sv_can.len, sv_right.len, sv_left.len,
                                   copy_strings);

    /* either len and spacing are unrepresentable or layout calculation had an overflow */
    if (!layout_valid) {
        return TGERR_INVALID_ARGUMENT;
    }

    if (buf == NULL || buf_size < layout.state_size) {
        if (required_size) *required_size = layout.state_size;
        return TGERR_INSUFFICIENT_BUFFER;
    }

    /* here we assume buf is properly aligned */
    /* todo: add debug checks? */
    st = (TrashGuyState *)buf;

    st->sprite_right = sv_right;
    st->sprite_left = sv_left;
    st->sprite_can = sv_can;
    st->sprite_space = sv_space;
    st->text.data = st->views_mem;
    st->text.len = len;
    st->arena.data = st->views_mem + len;
    st->arena.len = layout.arena_size - 1; /* minus nul */
    st->first_element_last_frame = felf;
    st->cur_frame = 0;
    st->max_frames = get_first_frame_for_element(felf, (unsigned)len) + 1;
    st->pos = 1;
    st->facing_right = 1;
    st->element_index = 0;
    st->flags = 0;
    st->out_buf = (char *)st + (layout.state_size - layout.buf_size);
    st->buf_size = layout.buf_size;

    if (!copy_strings) {
        /* copy user-provided string view array into text array */
        /* user will need to make sure each string in string view is valid until free is called */
        /* valid use-case for const static strings */
        memcpy(st->text.data, arr, len * sizeof(*st->text.data));
    } else {
        /* todo: technically default sprites are already static, so check if we default initialized any to save space? */
        /* copy strings from views and sprites to allocated linear memory block:
         * text={"a", "b", "c"}
         * "abc(> ^_^)><(^_^ <)U "
         * Offsets into this strings will be distributed into string views inside text and sprites
         */
        char *str_mem = (char *) st + layout.extra_mem_off;
        str_mem += strvarr_write_from_src(st->text.data, str_mem, arr, len);
        st->sprite_right.str = str_mem;
        tgstrv_memcpy(str_mem, sv_right.str, sv_right.len);
        str_mem += sv_right.len;
        st->sprite_left.str = str_mem;
        tgstrv_memcpy(str_mem, sv_left.str, sv_left.len);
        str_mem += sv_left.len;
        st->sprite_can.str = str_mem;
        tgstrv_memcpy(str_mem, sv_can.str, sv_can.len);
        str_mem += sv_can.len;
        st->sprite_space.str = str_mem;
        tgstrv_memcpy(str_mem, sv_space.str, sv_space.len);
    }

    /* init arena to 0th frame */
    {
        TGStrView *arena_data = st->arena.data;
        arena_data[0] = st->sprite_can;
        arena_data[1] = st->sprite_right;
        /* NULL terminator for tguy_get_arr() callers */
        arena_data[st->arena.len] = (TGStrView){NULL, 0};

        for (size_t i = 0; i < spacing; i++) {
            arena_data[2 + i] = st->sprite_space;
        }
        memcpy(&arena_data[2 + spacing], st->text.data, sizeof(arena_data[0]) * len);
    }
    return TGERR_OK;
}


TrashGuyState *tguy_from_arr_ex_2(const TGStrView arr[], size_t len, unsigned spacing, const TGStrView *sprite_space,
                                  const TGStrView *sprite_can, const TGStrView *sprite_right,
                                  const TGStrView *sprite_left, int keep_strings) {
    size_t required_size;
    TGErr err = tguy_init_arr_ex(NULL, 0, &required_size, arr, len, spacing, sprite_space, sprite_can, sprite_right,
                                 sprite_left, keep_strings);
    if (err != TGERR_INSUFFICIENT_BUFFER)
        return NULL;

    TrashGuyState *st = malloc(required_size);
    if (st == NULL)
        return NULL;

    (void) tguy_init_arr_ex(st, required_size, NULL, arr, len, spacing, sprite_space, sprite_can, sprite_right,
                            sprite_left, keep_strings);

    st->flags |= TGUY_FLAG_OWNS_MEMORY;
    return st;
}

TrashGuyState *tguy_from_arr_ex(const TGStrView arr[],
                                size_t len,
                                unsigned spacing,
                                const TGStrView *sprite_space,
                                const TGStrView *sprite_can,
                                const TGStrView *sprite_right,
                                const TGStrView *sprite_left) {
    return tguy_from_arr_ex_2(arr, len, spacing, sprite_space, sprite_can, sprite_right, sprite_left, 1);
}

TrashGuyState *tguy_from_arr(const TGStrView arr[], size_t len, unsigned spacing) {
    return tguy_from_arr_ex(arr, len, spacing, NULL, NULL, NULL, NULL);
}

#ifdef TGUY_USE_UTF8PROC

static size_t tguy_iterate_graphemes(
    const char *str, size_t *read_bytes, size_t strlen,
    size_t *start, size_t *end
) {
    utf8proc_int32_t break_state = 0, codepoint, prev_codepoint = -1;
    if (*read_bytes == strlen)
        return 0;
    *start = *read_bytes;
    *end = *start;
    while (*read_bytes < strlen) {
        /* utf8proc_iterate only reads up to 4 bytes */
        utf8proc_ssize_t n =
                utf8proc_iterate((unsigned char *) str + *read_bytes, TG_MIN(strlen - *read_bytes, 4u), &codepoint);
        if (n <= 0) {
            *read_bytes = (size_t) -1;
            return 0;
        }
        if (prev_codepoint >= 0 && utf8proc_grapheme_break_stateful(prev_codepoint, codepoint, &break_state)) {
            *end = *read_bytes;
            return 1;
        }
        *read_bytes += (size_t) n;
        *end = *read_bytes;
        prev_codepoint = codepoint;
    }
    return 1;
}

static size_t tguy_graphemes_len(const char *str, size_t len) {
    size_t read_bytes = 0;
    size_t start, end;
    size_t rlen = 0;
    while (tguy_iterate_graphemes((char *) str, &read_bytes, len, &start, &end)) {
        rlen++;
    }
    return read_bytes != (size_t)-1 ? rlen : (size_t)-1;
}

#elif defined TGUY_USE_WGRAPHEME
static size_t tguy_iterate_graphemes(
    const char *str, size_t *read_bytes, size_t strlen,
    size_t *start, size_t *end
) {
    wgrapheme_status_t status;
    *start = *read_bytes;
    *end = *start;
    status = wgrapheme_next_boundary(str, strlen, *read_bytes, end);
    if (status != WGRAPHEME_OK) {
        if (status != WGRAPHEME_DONE) {
            *read_bytes = (size_t)-1;
        }
        return 0;
    }
    *read_bytes = *end;
    return *end - *start;
}

static size_t tguy_graphemes_len(const char *str, size_t len) {
    size_t count = 0;
    if (wgrapheme_count(str, len, &count) != WGRAPHEME_OK) {
        return -1;
    }
    return count;
}

#else

/* todo: safer fallback? */
static char *tguy_utf8_next(const char *begin, const char *end) {
    size_t left = end - begin;
    size_t off;
    if (left == 0) return NULL;

    if ((*begin & 0x80) == 0x0) {
        off = 1;
    } else if ((*begin & 0xE0) == 0xC0) {
        off = 2;
    } else if ((*begin & 0xF0) == 0xE0) {
        off = 3;
    } else if ((*begin & 0xF8) == 0xF0) {
        off = 4;
    } else {
        return NULL;
    }

    if (off > left) return NULL;

    return (char *) (begin + off);
}

static size_t tguy_codepoints_len(const char *string, size_t len) {
    size_t rlen = 0;
    const char *start = string, *end = string + len;
    while (start < end) {
        start = tguy_utf8_next(start, end);
        if (start == NULL) return (size_t) -1;
        rlen++;
    }
    return rlen;
}
#endif


TrashGuyState *tguy_from_utf8_ex(const char string[], size_t len, unsigned spacing,
                                 const char *sprite_space, size_t sprite_space_len,
                                 const char *sprite_can, size_t sprite_can_len,
                                 const char *sprite_right, size_t sprite_right_len,
                                 const char *sprite_left, size_t sprite_left_len) {
    TrashGuyState *st = NULL;
    TGStrView *strarr = NULL;
    TGStrView sv_sprite_space, sv_sprite_can, sv_sprite_right, sv_sprite_left;
    size_t flen = 0;

    if (string == NULL) len = 0;

    len = (len == (size_t)-1) ? strlen(string) : len;

    if (len > 0) {
#ifndef TGUY_NO_GRAPHEME
        flen = tguy_graphemes_len(string, len);
#else
        flen = tguy_codepoints_len(string, len);
#endif
        if (flen == (size_t)-1 || !input_values_valid(flen, spacing)) return NULL;

        if (flen) {
            size_t strarr_size;
            if (tg_ckd_mul(&strarr_size, sizeof(*strarr), flen)) return NULL;
            strarr = malloc(strarr_size);
            if (strarr == NULL) return NULL;

            size_t i = 0;
#ifndef  TGUY_NO_GRAPHEME
            /* fill the array with ranges of the string representing whole utf-8 grapheme clusters */
            size_t read_bytes = 0;
            size_t start, end;
            while (tguy_iterate_graphemes(string, &read_bytes, len, &start, &end)) {
                cstr2tgstrv(&strarr[i++], &string[start], end - start);
            }
            if (read_bytes != len || i != flen) {
                free(strarr);
                return NULL;
            }
#else
            const char *start = string, *end = string + len;
            while (start < end) {
                const char *next = tguy_utf8_next(start, end);
                if (next == NULL) {
                    free(strarr);
                    return NULL;
                }
                cstr2tgstrv(&strarr[i++], start, (size_t)(next - start));
                start = next;
            }
#endif
        }
    }

    st = tguy_from_arr_ex(strarr, flen, spacing,
                          sprite_view(&sv_sprite_space, sprite_space, sprite_space_len),
                          sprite_view(&sv_sprite_can, sprite_can, sprite_can_len),
                          sprite_view(&sv_sprite_right, sprite_right, sprite_right_len),
                          sprite_view(&sv_sprite_left, sprite_left, sprite_left_len));
    free(strarr);
    return st;
}

TrashGuyState *tguy_from_utf8(const char string[], size_t len, unsigned spacing) {
    return tguy_from_utf8_ex(string, len, spacing,
                             NULL, 0,
                             NULL, 0,
                             NULL, 0,
                             NULL, 0);
}

TrashGuyState *tguy_from_cstr_arr_ex(const char *const arr[], size_t len, unsigned spacing,
                                     const char *sprite_space, size_t sprite_space_len,
                                     const char *sprite_can, size_t sprite_can_len,
                                     const char *sprite_right, size_t sprite_right_len,
                                     const char *sprite_left, size_t sprite_left_len) {
    TrashGuyState *st;
    TGStrView sv_sprite_space, sv_sprite_can, sv_sprite_right, sv_sprite_left;
    TGStrView *svarr = NULL;

    if (arr != NULL && len != 0) {
        size_t svarr_size;
        if (!input_values_valid(len, spacing) || tg_ckd_mul(&svarr_size, sizeof(*svarr), len)) return NULL;
        svarr = malloc(svarr_size);
        if (svarr == NULL) return NULL;
        /* create array of string views from C array */
        for (size_t i = 0; i < len; i++) {
            cstr2tgstrv_checked(&svarr[i], arr[i], (size_t)-1);
        }
    } else {
        len = 0;
    }

    st = tguy_from_arr_ex(svarr, len, spacing,
                          sprite_view(&sv_sprite_space, sprite_space, sprite_space_len),
                          sprite_view(&sv_sprite_can, sprite_can, sprite_can_len),
                          sprite_view(&sv_sprite_right, sprite_right, sprite_right_len),
                          sprite_view(&sv_sprite_left, sprite_left, sprite_left_len));
    free(svarr);
    return st;
}

TrashGuyState *tguy_from_cstr_arr(const char *const arr[], size_t len, unsigned spacing) {
    return tguy_from_cstr_arr_ex(arr, len, spacing,
                                 NULL, 0,
                                 NULL, 0,
                                 NULL, 0,
                                 NULL, 0
    );
}

void tguy_free(TrashGuyState *st) {
    if (st == NULL) return;
    if (st->flags & TGUY_FLAG_OWNS_MEMORY) {
        free(st);
    }
}

/**
 * In order to properly set frame we need to know few things beforehand:
 *  -# element_index for TrashGuyState::text[element_index] we're currently working on
 *  -# number of frames per element
 *  -# first frame (boundary) involving the work on element with element_index
 *  -# sub frame (frame index)
 *  -# direction
 *  -# index within the arena
 *
 *  All we know is desired frame and the first element's last frame index.
 *  -# Because of the get_first_frame_for_element() we know that initial frame of each element is computed as: \n
 *     <code> frame = element_index * (element_index + first_element_last_frame) </code> \n
 *     which after moving frame to the right,
 *     is equivalent to this <a href='https://en.wikipedia.org/wiki/Quadratic_formula'>quadratic equation</a>: \n
 *     <code> element_index<sup>2</sup> + first_element_last_frame*element_index - frame = 0 </code> \n
 *     <code> ax<sup>2</sup> + bx + c = 0 </code> \n
 *
 *     We solve this equation for element_index, which is x<sub>1</sub>. \n
 *     (x<sub>1</sub> means right wing of the parabola,
 *         x<sub>2</sub> (left side) is meaningless to us, valid indices/frames only reside on the right side) \n
 *     <code> x<sub>1</sub> = (-b + sqrt(b<sup>2</sup> - 4ac)) / 2a </code> \n
 *     but because c is always negative and a is always 1, we can rewrite it as: \n
 *     <code> x<sub>1</sub> = (sqrt(b<sup>2</sup> + 4*frame) - b) / 2 </code>, which is the final formula
 *
 *  -# Simple arithmetic progression, with each next element number of frames increases by 2.
 *
 *  -# We now have all the values needed to call get_first_frame_for_element().
 *
 *  -# <code> boundary <= (boundary + sub_frame) < boundary + frames_per_element </code>, \n
 *     thus <code> sub_frame = frame - boundary </code>
 *
 *  -# we spend the same number of frames moving left/right, if <code> sub_frame < (total / 2) </code> -> right, else -> left
 *
 *  -# index i within the arena is computed as <code> sub_frame % (total / 2) </code>
 */
unsigned tguy_set_frame(TrashGuyState *restrict st, unsigned frame) {
    /*         a                        b                              c       */
    /* (element_index)^2 + first_element_last_frame * element_index - frame = 0 */
    assert((ignored_"Frame is bigger than get_frames_count()", frame < st->max_frames));
    if (frame >= st->max_frames) return -1u;
    unsigned prev_frame = st->cur_frame;
    unsigned element_index;
    unsigned felf = st->first_element_last_frame;
    if (prev_frame == frame) return frame;

    if (prev_frame == frame - 1) {
        element_index = st->element_index + (!st->facing_right && st->pos == 1);
    } else {
        element_index = TG_GET_ELEM_INDEX_FROM_FRAME(felf, frame);
    }

    /* number of frames needed to process element, see 2 */
    unsigned frames_per_element = TG_ELEMENT_FRAMES_COUNT(felf, element_index);
    /* index of the frame in the frame series (up to frames_per_element) */
    unsigned sub_frame = (frame - get_first_frame_for_element(felf, element_index));
    /* if we're in the first half frames we're moving right, otherwise left */
    unsigned frames_per_direction = (frames_per_element / 2);
    unsigned right = (sub_frame < frames_per_direction);
    /* TrashGuy index yields 0 twice, the difference is whether we're moving right or left */
    unsigned i = (right) ? sub_frame : frames_per_element - sub_frame - 1;

    tguy_clear_field_delta(st, element_index, right);

    /* used to make set_frame faster by not setting same frame twice and to assert unset TrashGuyState */
    st->cur_frame = frame;
    st->element_index = element_index;
    st->pos = i + 1;
    st->facing_right = right;

    /* don't overwrite the trash can when placing the trash-guy */
    st->arena.data[i + 1] = (right) ? st->sprite_right : st->sprite_left;
    /* Draw the element TrashGuy carries if we're not beside the trash can */
    if (!right && i != 0) {
        st->arena.data[i] = st->text.data[element_index];
    }
    return frame;
}

unsigned tguy_set_pos(TrashGuyState *st, unsigned sprite_pos, unsigned facing_right, unsigned element_index) {
    /* We can't be in place of trash can sprite, and we can't be in place of last arena tile */
    /* last frame is the final one so pos can't be anything other than 1 facing right */
    if (sprite_pos == 0 || sprite_pos > st->arena.len - 1 || element_index > st->text.len) return -1u;

    if (element_index == st->text.len && (sprite_pos != 1 || !facing_right)) return -1u;

    unsigned frames_per_element = TG_ELEMENT_FRAMES_COUNT(st->first_element_last_frame, element_index);
    if (sprite_pos > frames_per_element / 2) return -1u;
    unsigned frame = get_first_frame_for_element(st->first_element_last_frame, element_index);

    frame += facing_right ? sprite_pos - 1 : frames_per_element - sprite_pos;
    tguy_set_frame(st, frame);
    return frame;
}

void tguy_get_frame_state(const TrashGuyState *st, unsigned *frame, unsigned *sprite_pos,
                          unsigned *facing_right, unsigned *element_index) {
    if (st == NULL) return;
    if (frame) *frame = st->cur_frame;
    if (sprite_pos) *sprite_pos = st->pos;
    if (facing_right) *facing_right = st->facing_right;
    if (element_index) *element_index = st->element_index;
}

size_t tguy_fprint(const TrashGuyState *st, FILE *fp) {
    assert(st->cur_frame != -1u);
    size_t len = 0;
    for (size_t i = 0, flen = st->arena.len; i < flen; i++) {
        TGStrView sv = st->arena.data[i];
        len += fwrite(sv.str, 1, sv.len, fp);
    }
    return len;
}


size_t tguy_print(const TrashGuyState *st) { return tguy_fprint(st, stdout); }

size_t tguy_sprint(const TrashGuyState *st, char *buf) {
    /* arena views are read through locals, otherwise the base pointer is reloaded after every copy */
    const TGStrView *views = st->arena.data;
    const size_t arena_len = st->arena.len;
    char *start = buf;
    for (size_t i = 0; i < arena_len; i++) {
        const TGStrView sv = views[i];
        if (sv.len) {
            tgstrv_memcpy(buf, sv.str, sv.len);
            buf += sv.len;
        }
    }
    *buf = '\0';
    return (size_t)(buf - start);
}

const TGStrView *tguy_get_arr(const TrashGuyState *st, size_t *len) {
    assert(st->cur_frame != (unsigned) -1);
    if (len != NULL) *len = st->arena.len;
    return st->arena.data;
}

unsigned tguy_get_frames_count(const TrashGuyState *st) { return st->max_frames; }

/**
 * Returns buffer size large enough to hold one frame including nul terminator,
 * the size is computed by the constructor and cached in TrashGuyState::buf_size
 */
size_t tguy_get_bsize(TrashGuyState *st) {
    return st->buf_size;
}

const char *tguy_get_string(TrashGuyState *st, size_t *len) {
    size_t plen;
    plen = tguy_sprint(st, st->out_buf);
    if (len != NULL) *len = plen;
    return st->out_buf;
}

unsigned tguy_get_first_frame_for_element(const TrashGuyState *st, unsigned element_index) {
    return get_first_frame_for_element(st->first_element_last_frame, element_index);
}

unsigned long tguy_get_version(void) {
    return (unsigned long)TGUY_VER_MAJOR << 16 | (unsigned long)TGUY_VER_MINOR << 8 | TGUY_VER_PATCH;
}
