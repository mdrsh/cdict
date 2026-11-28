#include "libcdict.h"
#include "libcdict_format.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CDICT_MAX_DEPTH 256

static inline int decode_int24(uint8_t const *ar)
{
  uint32_t v = ((uint32_t)ar[0] << 16) | ((uint32_t)ar[1] << 8) | (uint32_t)ar[2];
  if (v & 0x800000u)
    v |= 0xFF000000u;
  return (int)(int32_t)v;
}

static inline int decode_int32(uint8_t const *ar)
{
  uint32_t v = ((uint32_t)ar[0] << 24) | ((uint32_t)ar[1] << 16)
             | ((uint32_t)ar[2] << 8) | (uint32_t)ar[3];
  return (int)(int32_t)v;
}

static inline int min(int a, int b) { return (a < b) ? a : b; }

static inline bool is_valid_format(int fmt)
{
  return fmt == FORMAT_4_BITS || fmt == FORMAT_8_BITS
      || fmt == FORMAT_16_BITS || fmt == FORMAT_24_BITS;
}

static inline bool range_in_bounds(uint8_t const *start, uint8_t const *end,
    int off, size_t len)
{
  if (start == NULL || end == NULL || off < 0)
    return false;
  ptrdiff_t total = end - start;
  if (total < 0 || off > total)
    return false;
  return len <= (size_t)(total - off);
}

static inline bool node_is_valid(uint8_t const *start, uint8_t const *end,
    void const *node)
{
  if (node == NULL || start == NULL || end == NULL)
    return false;
  uintptr_t un = (uintptr_t)node;
  uintptr_t us = (uintptr_t)start;
  uintptr_t ue = (uintptr_t)end;
  if (un < us || un >= ue)
    return false;
  size_t avail = (size_t)(ue - un);
  switch (NODE_KIND(node))
  {
    case BRANCHES:
    {
      if (avail < sizeof(branches_t))
        return false;
      branches_t const *b = (branches_t const*)node;
      if (!is_valid_format(BRANCHES_BRANCHES_FORMAT(b))
          || !is_valid_format(BRANCHES_NUMBERS_FORMAT(b)))
        return false;
      size_t len = b->length;
      size_t total = sizeof(branches_t) + len
          + (size_t)FORMAT_ARRAY_SIZE(BRANCHES_BRANCHES_FORMAT(b), len)
          + (size_t)FORMAT_ARRAY_SIZE(BRANCHES_NUMBERS_FORMAT(b), len);
      return avail >= total;
    }
    case PREFIX:
    {
      if (avail < sizeof(prefix_t))
        return false;
      prefix_t const *p = (prefix_t const*)node;
      size_t plen = PREFIX_LENGTH(p);
      return plen > 0 && avail >= sizeof(prefix_t) + plen;
    }
    default:
      return false;
  }
}

static inline void const *safe_ptr_node(cdict_t const *dict,
    void const *parent_node, int ptr)
{
  if (dict == NULL || parent_node == NULL || dict->data_start == NULL || dict->data_end == NULL)
    return NULL;
  if ((uint8_t const*)parent_node < dict->data_start
      || (uint8_t const*)parent_node >= dict->data_end)
    return NULL;
  ptrdiff_t parent_off = (uint8_t const*)parent_node - dict->data_start;
  ptrdiff_t total = dict->data_end - dict->data_start;
  int rel = (int)((uint32_t)ptr & (uint32_t)PTR_OFFSET_MASK);
  ptrdiff_t target_off = parent_off + rel;
  if (target_off < 0 || target_off >= total)
    return NULL;
  void const *node = dict->data_start + target_off;
  return node_is_valid(dict->data_start, dict->data_end, node) ? node : NULL;
}

/** ************************************************************************
    cdict_of_string
    ************************************************************************ */

cdict_cnstr_result_t cdict_of_string(char const *data, int size,
    cdict_header_t *dst)
{
  if (data == NULL || dst == NULL || size < (int)sizeof(header_t))
    return CDICT_NOT_A_DICTIONARY;
  header_t const *src_h = (void const*)data;
  if (memcmp(src_h->magic, HEADER_MAGIC, sizeof(src_h->magic)) != 0)
    return CDICT_NOT_A_DICTIONARY;
  if (src_h->version != FORMAT_VERSION)
    return CDICT_UNSUPPORTED_FORMAT;
  int n_dicts = src_h->dict_count;
  int min_size = (int)sizeof(header_t) + n_dicts * (int)sizeof(dict_header_t);
  if (size < min_size)
    return CDICT_NOT_A_DICTIONARY;
  uint8_t const *start = (uint8_t const*)data;
  uint8_t const *end = start + size;
  for (int i = 0; i < n_dicts; i++)
  {
    dict_header_t const *dh = &src_h->dicts[i];
    int name_off = decode_int32(dh->name_off);
    int root_off = decode_int32(dh->root_ptr);
    int freq_off = decode_int32(dh->freq_off);
    int aliases_len = decode_int24(dh->aliases_length);
    if (name_off < min_size || !range_in_bounds(start, end, name_off, 1)
        || memchr(start + name_off, '\0', (size_t)(size - name_off)) == NULL)
      return CDICT_NOT_A_DICTIONARY;
    if (root_off < min_size || !range_in_bounds(start, end, root_off, 1)
        || !node_is_valid(start, end, start + root_off))
      return CDICT_NOT_A_DICTIONARY;
    if (freq_off < min_size || freq_off > size)
      return CDICT_NOT_A_DICTIONARY;
    if (aliases_len < 0)
      return CDICT_NOT_A_DICTIONARY;
    if (aliases_len > 0)
    {
      int ak_fmt = ALIASES_KEY_FORMAT(dh);
      int av_fmt = ALIASES_VALUES_FORMAT(dh);
      int ak_off = decode_int32(dh->aliases_keys);
      int av_off = decode_int32(dh->aliases_values);
      if (!is_valid_format(ak_fmt) || !is_valid_format(av_fmt))
        return CDICT_NOT_A_DICTIONARY;
      if (ak_off < min_size || av_off < min_size
          || !range_in_bounds(start, end, ak_off, FORMAT_ARRAY_SIZE(ak_fmt, (size_t)aliases_len))
          || !range_in_bounds(start, end, av_off, FORMAT_ARRAY_SIZE(av_fmt, (size_t)aliases_len)))
        return CDICT_NOT_A_DICTIONARY;
    }
  }
  *dst = (cdict_header_t){
    .data = data,
    .n_dicts = n_dicts,
    .total_size = size
  };
  return CDICT_OK;
}

void cdict_get_dict(cdict_header_t const *header, int i, cdict_t *dst)
{
  if (header == NULL || dst == NULL || i < 0 || i >= header->n_dicts)
    return;
  uint8_t const *start = (uint8_t const*)header->data;
  uint8_t const *end = start + header->total_size;
  dict_header_t const *dh = &((header_t const*)start)->dicts[i];
  int freq_off = decode_int32(dh->freq_off);
  int aliases_len = decode_int24(dh->aliases_length);
  *dst = (cdict_t){
    .name = (char const*)(start + decode_int32(dh->name_off)),
    .root_node = start + decode_int32(dh->root_ptr),
    .freq = start + freq_off,
    .aliases_header = dh->aliases_header,
    .aliases_length = aliases_len,
    .aliases_keys = (aliases_len > 0) ? (start + decode_int32(dh->aliases_keys)) : NULL,
    .aliases_values = (aliases_len > 0) ? (start + decode_int32(dh->aliases_values)) : NULL,
    .data_start = start,
    .data_end = end,
    .freq_size = (freq_off >= 0 && freq_off <= header->total_size)
        ? (size_t)(header->total_size - freq_off) : 0,
  };
}

char const* cdict_cnstr_result_to_string(cdict_cnstr_result_t r)
{
  switch (r)
  {
    case CDICT_OK: return "OK";
    case CDICT_NOT_A_DICTIONARY: return "Not a dictionary";
    case CDICT_UNSUPPORTED_FORMAT: return "Unsupported format";
  }
  return "";
}

int cdict_format_version() { return FORMAT_VERSION; }

/** ************************************************************************
    Aliases
    ************************************************************************ */

/** Search for [key] in the complete tree encoded in array [ar] with format
    [fmt] and length [length]. Return [-1] if the key is not found. */
static int complete_tree_search_unsigned(uint8_t const *ar, format_t fmt,
    unsigned int length, unsigned int key)
{
  unsigned int i = 0;
  while (i < length)
  {
    unsigned int ar_i = sized_int_array_unsigned(ar, fmt, i);
    if (ar_i == key)
      return i;
    i = i * 2 + ((key < ar_i) ? 1 : 2);
  }
  return -1;
}

/** Return the new index if an alias exists or [-1]. */
static int resolve_alias(cdict_t const *dict, int index)
{
  if (dict == NULL || dict->aliases_length <= 0 || index < 0)
    return -1;
  int i =
    complete_tree_search_unsigned(dict->aliases_keys,
        ALIASES_KEY_FORMAT(dict), (unsigned int)dict->aliases_length, (unsigned int)index);
  if (i < 0)
    return -1;
  return sized_int_array_unsigned(dict->aliases_values,
        ALIASES_VALUES_FORMAT(dict), i);
}

/** ************************************************************************
    cdict_find
    ************************************************************************ */

static void cdict_find_node(cdict_t const *dict, void const *parent_node, int ptr,
    char const *word, char const *end, int index, cdict_result_t *result, int depth);

static void cdict_find_branches(cdict_t const *dict, branches_t const *b,
    char const *word, char const *end, int index, cdict_result_t *result, int depth)
{
  uchar c = (uchar)*word;
  int len = b->length;
  for (int i = 0; i < len;)
  {
    uchar l = b->labels[i];
    if (c == l)
    {
      index += branch_number(b, i);
      cdict_find_node(dict, b, branch(b, i), word + 1, end, index, result, depth + 1);
      return;
    }
    else if (c < l)
      i = i * 2 + 1;
    else
      i = i * 2 + 2;
  }
}

static void find_ends(intptr_t prefix_ptr, int index, bool found,
    cdict_result_t *result)
{
  result->found = found;
  result->index = index;
  result->prefix_ptr = prefix_ptr;
  result->original_index = index;
}

static void cdict_find_prefix(cdict_t const *dict, prefix_t const *node,
    char const *word, char const *end, int index, cdict_result_t *result, int depth)
{
  uchar const *prefix = node->prefix;
  uchar const *prefix_end = prefix + PREFIX_LENGTH(node);
  int next_ptr = decode_int24(node->next_ptr);
  while (word < end && prefix < prefix_end)
  {
    uchar c = (uchar)*word++;
    if (c != *(prefix++)) return; // Prefix doesn't match
  }
  if (prefix == prefix_end) // Prefix matches
    return cdict_find_node(dict, node, next_ptr, word, end, index, result, depth + 1);
  if (word == end) // Query ends inside prefix
    return find_ends(PREFIX_PTR(next_ptr, node), index, false, result);
}

static void cdict_find_node(cdict_t const *dict, void const *parent_node, int ptr,
    char const *word, char const *end, int index, cdict_result_t *result, int depth)
{
  if (depth >= CDICT_MAX_DEPTH)
    return;
  bool is_final = PTR_IS_FINAL(ptr);
  void const *node = safe_ptr_node(dict, parent_node, ptr);
  if (node == NULL)
    return;
  if (word == end)
    return find_ends(PREFIX_PTR(ptr, parent_node), index, is_final, result);
  if (is_final)
    index++;
  switch (NODE_KIND(node))
  {
    case BRANCHES:
      return cdict_find_branches(dict, node, word, end, index, result, depth);
    case PREFIX: return cdict_find_prefix(dict, node, word, end, index, result, depth);
    default: return;
  }
}

#define RESULT_T_INIT ((cdict_result_t){ \
    .found = false, .index = 0, .prefix_ptr = 0, .original_index = 0 })

void cdict_find(cdict_t const *dict, char const *word, int word_size,
    cdict_result_t *result)
{
  if (result == NULL)
    return;
  *result = RESULT_T_INIT;
  if (dict == NULL || word == NULL || word_size < 0 || dict->root_node == NULL)
    return;
  cdict_find_node(dict, dict->root_node, 0, word, word + word_size, 0,
      result, 0);
  if (result->found)
  {
    int alias = resolve_alias(dict, result->index);
    if (alias >= 0)
      result->index = alias;
  }
}

/** ************************************************************************
    cdict_freq
    ************************************************************************ */

int cdict_freq(cdict_t const *dict, int index)
{
  if (dict == NULL || dict->freq == NULL || index < 0
      || (size_t)(index / 2) >= dict->freq_size)
    return 0;
  uint8_t f = dict->freq[index / 2];
  if (index & 1) f = f >> 4;
  return f & 0xF;
}

/** ************************************************************************
    cdict_word
    ************************************************************************ */

static int cdict_word_node(cdict_t const *dict, void const *parent_node, int ptr, int index,
    char *dst, int dsti, int max_len, int depth);

static int cdict_word_branches(cdict_t const *dict, branches_t const *b, int index,
    char *dst, int dsti, int max_len, int depth)
{
  // The 'number' field of each transition is in the same order as the labels.
  int len = b->length;
  int next = 0;
  int next_number = 0;
  for (int i = 0; i < len;)
  {
    int ni = branch_number(b, i);
    int bi = branch(b, i);
    if (ni > index)
      i = i * 2 + 1;
    else
    {
      next = bi;
      next_number = ni;
      dst[dsti] = b->labels[i];
      i = i * 2 + 2;
    }
  }
  if (next == 0)
    return dsti;
  return cdict_word_node(dict, b, next, index - next_number, dst, dsti + 1,
      max_len, depth + 1);
}

static int cdict_word_prefix(cdict_t const *dict, prefix_t const *p, int index,
    char *dst, int dsti, int max_len, int depth)
{
  int end = dsti + PREFIX_LENGTH(p);
  uchar const *prefix = p->prefix;
  if (end > max_len)
    end = max_len;
  while (dsti < end)
    dst[dsti++] = *(prefix++);
  return cdict_word_node(dict, p, decode_int24(p->next_ptr), index, dst, end, max_len, depth + 1);
}

static int cdict_word_node(cdict_t const *dict, void const *parent_node, int ptr, int index,
    char *dst, int dsti, int max_len, int depth)
{
  if (dsti >= max_len || depth >= CDICT_MAX_DEPTH)
    return dsti;
  void const *node = safe_ptr_node(dict, parent_node, ptr);
  if (node == NULL)
    return dsti;
  if (PTR_IS_FINAL(ptr))
  {
    if (index == 0)
      return dsti;
    index--;
  }
  switch (NODE_KIND(node))
  {
    case BRANCHES: return cdict_word_branches(dict, node, index, dst, dsti, max_len, depth);
    case PREFIX: return cdict_word_prefix(dict, node, index, dst, dsti, max_len, depth);
  }
  return dsti;
}

int cdict_word(cdict_t const *dict, int index, char *dst, int max_length)
{
  if (dict == NULL || dst == NULL || index < 0 || max_length <= 0 || dict->root_node == NULL)
    return 0;
  return cdict_word_node(dict, dict->root_node, 0, index, dst, 0, max_length, 0);
}

/** ************************************************************************
    Priority max-queue storing the N most frequent words.
    ************************************************************************ */

typedef struct
{
  unsigned int freq:4;
  unsigned int index:28;
} word_freq_t;

/** Orders by decreasing frequencies. Elements with the same frequency are
    ordered by increasing [index] value, which corresponds to the alphabetical
    order. */
static int word_freq_compare(void const *a_, void const *b_)
{
  word_freq_t const *a = a_;
  word_freq_t const *b = b_;
  int d = b->freq - a->freq;
  if (d != 0) return d;
  return a->index - b->index;
}

typedef struct
{
  word_freq_t *q;
  int ends; // Cannot be bigger than [max_length].
  int max_length;
} priority_t;

static void priority_init(priority_t *p, word_freq_t *q, int q_len)
{
  *p = (priority_t){ .q = q, .ends = 0, .max_length = q_len };
}

/** This modifies the structure [p] inplace and then empties it. Returns the
    number of elements written to [dst]. */
static int priority_to_sorted_array(priority_t *p, int *dst, int count)
{
  qsort(p->q, p->ends, sizeof(word_freq_t), &word_freq_compare);
  count = min(count, p->ends);
  for (int i = 0; i < count; i++)
    dst[i] = p->q[i].index;
  p->ends = 0;
  return count;
}

/** Push an element and remove the lowest ranking element at the same time.
    The removed element can be the same as the element being added. This
    function works even when the queue is full. */
static void priority_pushpop(priority_t *p, word_freq_t new)
{
  word_freq_t *q = p->q;
  if (p->ends == 0 || word_freq_compare(&q[0], &new) <= 0)
    return;
  int i = 0, biggest = 0, ends = p->ends;
  while (true)
  {
    int left = i * 2 + 1, right = i * 2 + 2;
    if (left >= ends)
      break;
    biggest = (right < ends && word_freq_compare(&q[right], &q[left]) > 0) ?
      right : left;
    if (word_freq_compare(&q[biggest], &new) <= 0)
      break;
    q[i] = q[biggest];
    i = biggest;
  }
  q[i] = new;
}

/** Add a word to the priority queue, possibly removing an other word from it.
    Do nothing if the queue is full and the new word ranks higher than any
    other word already stored. Words are ordered with [word_freq_compare()]. */
static void priority_add(priority_t *p, int freq, int index)
{
  word_freq_t new = (word_freq_t){ .freq = freq, .index = index };
  if (p->ends == p->max_length)
  {
    priority_pushpop(p, new);
    return;
  }
  word_freq_t *q = p->q;
  int i = p->ends;
  p->ends++;
  while (i > 0)
  {
    int parent = (i - 1) / 2;
    if (word_freq_compare(&q[parent], &new) >= 0)
      break;
    q[i] = q[parent];
    i = parent;
  }
  q[i] = new;
}

/** Resole aliases and call [priority_add]. */
static void priority_add_resolved(cdict_t const *dict, priority_t *dst,
    int index)
{
  int alias = resolve_alias(dict, index);
  if (alias >= 0)
    index = alias;
  priority_add(dst, cdict_freq(dict, index), index);
}

/** ************************************************************************
    cdict_suffixes
    ************************************************************************ */

static void suffixes(cdict_t const *dict, void const *parent_node, int ptr,
    int index, priority_t *dst, int depth);

static void suffixes_branches(cdict_t const *dict, branches_t const *b,
    int index, priority_t *dst, int depth)
{
  int len = b->length;
  for (int i = 0; i < len; i++)
    suffixes(dict, b, branch(b, i), index + branch_number(b, i), dst, depth + 1);
}

static void suffixes(cdict_t const *dict, void const *parent_node, int ptr,
    int index, priority_t *dst, int depth)
{
  if (depth >= CDICT_MAX_DEPTH)
    return;
  void const *node = safe_ptr_node(dict, parent_node, ptr);
  if (node == NULL)
    return;
  if (PTR_IS_FINAL(ptr))
  {
    priority_add_resolved(dict, dst, index);
    index++;
  }
  switch (NODE_KIND(node))
  {
    case BRANCHES:
      suffixes_branches(dict, node, index, dst, depth);
      break;
    case PREFIX:
      suffixes(dict, node, decode_int24(((prefix_t const*)node)->next_ptr),
          index, dst, depth + 1);
      break;
  }
}

int cdict_suffixes(cdict_t const *dict, cdict_result_t const *r, int *dst,
    int count)
{
  if (dict == NULL || r == NULL || dst == NULL || count <= 0 || r->prefix_ptr == 0)
    return 0;
  void const *parent = PREFIX_PTR_PARENT(r->prefix_ptr);
  if (dict->data_start == NULL || dict->data_end == NULL
      || (uint8_t const*)parent < dict->data_start
      || (uint8_t const*)parent >= dict->data_end)
    return 0;
  word_freq_t words[count];
  priority_t queue;
  priority_init(&queue, words, count);
  suffixes(dict, parent, PREFIX_PTR_PTR(r->prefix_ptr), r->original_index, &queue, 0);
  return priority_to_sorted_array(&queue, dst, count);
}

/** ************************************************************************
    cdict_distance
    ************************************************************************ */

static void distance(cdict_t const *dict, void const *parent_node, int ptr,
    char const *word, char const *end, int index, int dist, priority_t *q, int depth);

static void distance_branches(cdict_t const *dict, branches_t const *b,
    char const *word, char const *end, int index, int dist, priority_t *q, int depth)
{
  int len = b->length;
  uchar c = (uchar)*word;
  for (int i = 0; i < len; i++)
  {
    int next_index = index + branch_number(b, i);
    int bi = branch(b, i);
    if (c == b->labels[i])
    {
      distance(dict, b, bi, word + 1, end, next_index, dist, q, depth + 1);
    }
    else
    {
      // Change a letter
      distance(dict, b, bi, word + 1, end, next_index, dist - 1, q, depth + 1);
      // Add a letter
      distance(dict, b, bi, word, end, next_index, dist - 1, q, depth + 1);
    }
  }
}

/** Levenshtein distance between the strings 'a' and 'b'. */
static int levenshtein_distance(char const *a, int a_length,
    char const *b, int b_length)
{
  if (a_length < 0) a_length = 0;
  if (b_length < 0) b_length = 0;
  // From https://en.wikipedia.org/wiki/Levenshtein_distance
  int array[(b_length + 1) * 2];
  int *v0 = array;
  int *v1 = v0 + b_length + 1;
  for (int i = 0; i <= b_length; i++)
    v0[i] = i;
  for (int i = 0; i < a_length; i++)
  {
    v1[0] = i + 1;
    for (int j = 0; j < b_length; j++)
    {
      int del = v0[j + 1] + 1;
      int ins = v1[j] + 1;
      int rpl = v0[j] + ((a[i] == b[j]) ? 0 : 1);
      v1[j + 1] = min(del, min(ins, rpl));
    }
    int *swap = v0;
    v0 = v1; v1 = swap;
  }
  return v0[b_length];
}

static void distance_prefix(cdict_t const *dict, prefix_t const *p,
    char const *word, char const *end, int index, int dist, priority_t *q, int depth)
{
  int len = PREFIX_LENGTH(p);
  int word_len = (int)(((intptr_t)end) - ((intptr_t)word));
  int common_len = min(word_len, len);
  int pdist =
    levenshtein_distance(word, common_len, (char const*)p->prefix, common_len);
  int next_ptr = decode_int24(p->next_ptr);
  if (word_len < len)
  {
    if (pdist + 1 == dist)
      return suffixes(dict, p, next_ptr, index, q, depth + 1);
    pdist += len - word_len;
  }
  int next_dist = dist - pdist;
  for (int i = common_len; i >= 0 && next_dist >= 0; i--)
  {
    // Add suffixes of 'p', including the empty suffix.
    distance(dict, p, next_ptr, word + i, end, index, next_dist, q, depth + 1);
    next_dist--;
  }
}

static void distance(cdict_t const *dict, void const *parent_node, int ptr,
    char const *word, char const *end, int index, int dist, priority_t *q, int depth)
{
  if (depth >= CDICT_MAX_DEPTH)
    return;
  if (dist == 0)
  {
    cdict_result_t r = RESULT_T_INIT;
    cdict_find_node(dict, parent_node, ptr, word, end, index, &r, depth);
    if (r.found)
      priority_add_resolved(dict, q, r.index);
    return;
  }
  void const *node = safe_ptr_node(dict, parent_node, ptr);
  if (node == NULL)
    return;
  if (PTR_IS_FINAL(ptr))
    index++;
  if (word == end)
  {
    // Adding a suffixe of any length is a single edit
    // Remove the final flag before calling [suffixes] to avoid returning the
    // queried word and to avoid incrementing [index] twice.
    if (dist == 1)
      suffixes(dict, node, 0, index, q, depth + 1);
    return;
  }
  switch (NODE_KIND(node))
  {
    case BRANCHES:
      // Remove a letter
      distance(dict, node, 0, word + 1, end, index, dist - 1, q, depth + 1);
      return distance_branches(dict, node, word, end, index, dist, q, depth);
    case PREFIX:
      return distance_prefix(dict, node, word, end, index, dist, q, depth);
  }
}

int cdict_distance(cdict_t const *dict, char const *word, int wlen, int dist,
    int *dst, int count)
{
  if (dict == NULL || word == NULL || dst == NULL || wlen < 0 || dist < 0
      || count <= 0 || dict->root_node == NULL)
    return 0;
  word_freq_t words[count];
  priority_t queue;
  priority_init(&queue, words, count);
  distance(dict, dict->root_node, 0, word, word + wlen, 0, dist, &queue, 0);
  return priority_to_sorted_array(&queue, dst, count);
}
