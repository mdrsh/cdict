#include <jni.h>
#include <libcdict.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "juloo_cdict.h"

#pragma GCC diagnostic ignored "-Wunused-parameter"

#define CDICT_MAX_RESULTS 1024
#define CDICT_MAX_QUERY_JCHARS 4096
#define CDICT_STACK_JCHARS 85
#define CDICT_STACK_UTF8 (CDICT_STACK_JCHARS * 3 + 1)
#define CDICT_WORD_MAX_BYTES 2048

/** Structure pointed to by the [header_ptr] field in [Cdict.Header]. */
typedef struct
{
  cdict_header_t header;
  cdict_t const *dicts;
  char data[];
} header_value;

// JNI IDs for the Result class.
static struct
{
  jclass class;
  jfieldID found;
  jfieldID index;
  jfieldID prefix_ptr;
  jfieldID original_index;
} Result;

static jobject result_to_java(JNIEnv *env, cdict_result_t const *result)
{
  if (Result.class == NULL)
    return NULL;
  jobject jresult = (*env)->AllocObject(env, Result.class);
  if (jresult == NULL || (*env)->ExceptionCheck(env))
    return NULL;
  (*env)->SetBooleanField(env, jresult, Result.found, result->found);
  (*env)->SetIntField(env, jresult, Result.index, result->index);
  (*env)->SetLongField(env, jresult, Result.prefix_ptr,
      (jlong)(uintptr_t)result->prefix_ptr);
  (*env)->SetIntField(env, jresult, Result.original_index,
      result->original_index);
  return jresult;
}

static void result_of_java(JNIEnv *env, jobject jresult, cdict_result_t *dst)
{
  dst->found = (*env)->GetBooleanField(env, jresult, Result.found);
  dst->index = (*env)->GetIntField(env, jresult, Result.index);
  dst->prefix_ptr = (intptr_t)(*env)->GetLongField(env, jresult, Result.prefix_ptr);
  dst->original_index = (*env)->GetIntField(env, jresult, Result.original_index);
}

static jintArray jarray_of_int_array(JNIEnv *env, int const *src, int len)
{
  if (len < 0)
    len = 0;
  jintArray ar = (*env)->NewIntArray(env, len);
  if (ar == NULL || (*env)->ExceptionCheck(env))
    return NULL;
  if (len > 0 && src != NULL)
    (*env)->SetIntArrayRegion(env, ar, 0, len, src);
  return ar;
}

static size_t encode_utf16_to_utf8(jchar const *src, jsize jlen, char *dst)
{
  size_t o = 0;
  for (jsize i = 0; i < jlen; i++)
  {
    uint32_t c = src[i];
    if (c < 0x80u)
    {
      dst[o++] = (char)c;
    }
    else if (c < 0x800u)
    {
      dst[o++] = (char)(0xC0u | (c >> 6));
      dst[o++] = (char)(0x80u | (c & 0x3Fu));
    }
    else if (c >= 0xD800u && c <= 0xDBFFu && i + 1 < jlen)
    {
      uint32_t lo = src[i + 1];
      if (lo >= 0xDC00u && lo <= 0xDFFFu)
      {
        uint32_t cp = 0x10000u + (((c - 0xD800u) << 10) | (lo - 0xDC00u));
        dst[o++] = (char)(0xF0u | (cp >> 18));
        dst[o++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        dst[o++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        dst[o++] = (char)(0x80u | (cp & 0x3Fu));
        i++;
      }
      else
      {
        dst[o++] = (char)0xEF;
        dst[o++] = (char)0xBF;
        dst[o++] = (char)0xBD;
      }
    }
    else if (c >= 0xD800u && c <= 0xDFFFu)
    {
      dst[o++] = (char)0xEF;
      dst[o++] = (char)0xBF;
      dst[o++] = (char)0xBD;
    }
    else
    {
      dst[o++] = (char)(0xE0u | (c >> 12));
      dst[o++] = (char)(0x80u | ((c >> 6) & 0x3Fu));
      dst[o++] = (char)(0x80u | (c & 0x3Fu));
    }
  }
  dst[o] = '\0';
  return o;
}

static char const *jstring_to_utf8(JNIEnv *env, jstring jword,
    char *stack_utf8, size_t *out_len, char **heap_alloc)
{
  *heap_alloc = NULL;
  *out_len = 0;
  if (jword == NULL)
    return NULL;
  jsize jlen = (*env)->GetStringLength(env, jword);
  if (jlen < 0 || jlen > CDICT_MAX_QUERY_JCHARS)
    return NULL;
  if (jlen == 0)
  {
    stack_utf8[0] = '\0';
    return stack_utf8;
  }
  jchar stack_jchars[CDICT_STACK_JCHARS];
  jchar *jbuf = stack_jchars;
  jchar *heap_jchars = NULL;
  char *out = stack_utf8;
  if (jlen > CDICT_STACK_JCHARS)
  {
    heap_jchars = malloc((size_t)jlen * sizeof(jchar));
    *heap_alloc = malloc((size_t)jlen * 3u + 1u);
    if (heap_jchars == NULL || *heap_alloc == NULL)
    {
      free(heap_jchars);
      free(*heap_alloc);
      *heap_alloc = NULL;
      return NULL;
    }
    jbuf = heap_jchars;
    out = *heap_alloc;
  }
  (*env)->GetStringRegion(env, jword, 0, jlen, jbuf);
  if ((*env)->ExceptionCheck(env))
  {
    free(heap_jchars);
    free(*heap_alloc);
    *heap_alloc = NULL;
    return NULL;
  }
  *out_len = encode_utf16_to_utf8(jbuf, jlen, out);
  free(heap_jchars);
  return out;
}

static jsize decode_utf8_to_utf16(uint8_t const *src, int len, jchar *dst)
{
  jsize o = 0;
  int i = 0;
  while (i < len)
  {
    uint8_t b0 = src[i];
    if (b0 < 0x80u)
    {
      dst[o++] = (jchar)b0;
      i++;
    }
    else if ((b0 & 0xE0u) == 0xC0u && i + 1 < len)
    {
      uint8_t b1 = src[i + 1];
      uint32_t cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
      if ((b1 & 0xC0u) == 0x80u && cp >= 0x80u)
        dst[o++] = (jchar)cp;
      else
        dst[o++] = 0xFFFD;
      i += 2;
    }
    else if ((b0 & 0xF0u) == 0xE0u && i + 2 < len)
    {
      uint8_t b1 = src[i + 1];
      uint8_t b2 = src[i + 2];
      uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12)
          | ((uint32_t)(b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
      if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u
          && cp >= 0x800u && (cp < 0xD800u || cp > 0xDFFFu))
        dst[o++] = (jchar)cp;
      else
        dst[o++] = 0xFFFD;
      i += 3;
    }
    else if ((b0 & 0xF8u) == 0xF0u && i + 3 < len)
    {
      uint8_t b1 = src[i + 1];
      uint8_t b2 = src[i + 2];
      uint8_t b3 = src[i + 3];
      uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18)
          | ((uint32_t)(b1 & 0x3Fu) << 12)
          | ((uint32_t)(b2 & 0x3Fu) << 6)
          | (b3 & 0x3Fu);
      if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u
          && (b3 & 0xC0u) == 0x80u && cp >= 0x10000u && cp <= 0x10FFFFu)
      {
        cp -= 0x10000u;
        dst[o++] = (jchar)(0xD800u + (cp >> 10));
        dst[o++] = (jchar)(0xDC00u + (cp & 0x3FFu));
      }
      else
      {
        dst[o++] = 0xFFFD;
      }
      i += 4;
    }
    else
    {
      dst[o++] = 0xFFFD;
      i++;
    }
  }
  return o;
}

/** Methods */

JNIEXPORT jint JNICALL Java_juloo_cdict_Cdict_format_1version(JNIEnv *env,
    jclass jcls)
{
  return cdict_format_version();
}

JNIEXPORT void JNICALL Java_juloo_cdict_Cdict_init(JNIEnv *env, jclass jcls)
{
  jclass cls = (*env)->FindClass(env, "juloo/cdict/Cdict$Result");
  if (cls == NULL || (*env)->ExceptionCheck(env))
    return;
  Result.class = (*env)->NewGlobalRef(env, cls);
  (*env)->DeleteLocalRef(env, cls);
  if (Result.class == NULL)
    return;
  Result.found = (*env)->GetFieldID(env, Result.class, "found", "Z");
  Result.index = (*env)->GetFieldID(env, Result.class, "index", "I");
  Result.prefix_ptr = (*env)->GetFieldID(env, Result.class, "prefix_ptr", "J");
  Result.original_index = (*env)->GetFieldID(env, Result.class, "original_index", "I");
}

static jlong throw_construction_error(JNIEnv *env, char const *msg)
{
  jclass cls = (*env)->FindClass(env, "juloo/cdict/Cdict$ConstructionError");
  if (cls != NULL)
    (*env)->ThrowNew(env, cls, msg);
  return 0;
}

JNIEXPORT jlong JNICALL Java_juloo_cdict_Cdict_of_1bytes_1native
  (JNIEnv *env, jclass _cls, jbyteArray data)
{
  if (data == NULL)
    return throw_construction_error(env, "null data");
  jsize const len = (*env)->GetArrayLength(env, data);
  if (len < 0 || (size_t)len > SIZE_MAX - sizeof(header_value))
    return throw_construction_error(env, "invalid dictionary size");
  // Allocate and copy the dictionary data on the C heap.
  header_value *hv = malloc(sizeof(header_value) + (size_t)len);
  if (hv == NULL)
    return throw_construction_error(env, "out of memory");
  (*env)->GetByteArrayRegion(env, data, 0, len, (jbyte*)hv->data);
  if ((*env)->ExceptionCheck(env))
  {
    free(hv);
    return 0;
  }
  cdict_cnstr_result_t r = cdict_of_string(hv->data, len, &hv->header);
  if (r != CDICT_OK)
  {
    free(hv);
    return throw_construction_error(env, cdict_cnstr_result_to_string(r));
  }
  int n_dicts = hv->header.n_dicts;
  if (n_dicts < 0 || (size_t)n_dicts > SIZE_MAX / sizeof(cdict_t))
  {
    free(hv);
    return throw_construction_error(env, "invalid dictionary count");
  }
  cdict_t *dicts = (n_dicts > 0) ? malloc(sizeof(cdict_t) * (size_t)n_dicts) : NULL;
  if (n_dicts > 0 && dicts == NULL)
  {
    free(hv);
    return throw_construction_error(env, "out of memory");
  }
  for (int i = 0; i < n_dicts; i++)
    cdict_get_dict(&hv->header, i, &dicts[i]);
  hv->dicts = dicts;
  return (jlong)(uintptr_t)hv;
}

JNIEXPORT jobjectArray JNICALL Java_juloo_cdict_Cdict_00024Header_get_1dicts_1native
  (JNIEnv *env, jobject this, jlong header_ptr)
{
  jclass cdict_cls = (*env)->FindClass(env, "juloo/cdict/Cdict");
  if (cdict_cls == NULL || (*env)->ExceptionCheck(env))
    return NULL;
  header_value const *hv = (header_value const*)(uintptr_t)header_ptr;
  if (hv == NULL || hv->header.n_dicts <= 0 || hv->dicts == NULL)
    return (*env)->NewObjectArray(env, 0, cdict_cls, NULL);
  jmethodID cdict_cnstr = (*env)->GetMethodID(env, cdict_cls, "<init>",
      "(Ljava/lang/String;JLjuloo/cdict/Cdict$Header;)V");
  if (cdict_cnstr == NULL || (*env)->ExceptionCheck(env))
    return NULL;
  int n_dicts = hv->header.n_dicts;
  jobjectArray jdicts = (*env)->NewObjectArray(env, n_dicts, cdict_cls, NULL);
  if (jdicts == NULL || (*env)->ExceptionCheck(env))
    return NULL;
  for (int i = 0; i < n_dicts; i++)
  {
    jstring jname = (*env)->NewStringUTF(env, hv->dicts[i].name);
    if (jname == NULL || (*env)->ExceptionCheck(env))
      return NULL;
    jobject jdict = (*env)->NewObject(env, cdict_cls, cdict_cnstr, jname,
        (jlong)(uintptr_t)&hv->dicts[i], this);
    (*env)->DeleteLocalRef(env, jname);
    if (jdict == NULL || (*env)->ExceptionCheck(env))
      return NULL;
    (*env)->SetObjectArrayElement(env, jdicts, i, jdict);
    (*env)->DeleteLocalRef(env, jdict);
    if ((*env)->ExceptionCheck(env))
      return NULL;
  }
  return jdicts;
}

JNIEXPORT void JNICALL Java_juloo_cdict_Cdict_finalize_1header
  (JNIEnv *env, jclass _cls, jlong header_ptr)
{
  header_value *hv = (header_value*)(uintptr_t)header_ptr;
  if (hv != NULL)
  {
    free((void*)hv->dicts);
    free(hv);
  }
}

JNIEXPORT jobject JNICALL Java_juloo_cdict_Cdict_find_1native
  (JNIEnv *env, jobject _self, jlong dictl, jstring jword)
{
  cdict_t const *dict = (cdict_t const*)(uintptr_t)dictl;
  cdict_result_t result = { .found = false, .index = 0, .prefix_ptr = 0, .original_index = 0 };
  if (dict == NULL || jword == NULL)
    return result_to_java(env, &result);
  char stack_utf8[CDICT_STACK_UTF8];
  char *heap_alloc = NULL;
  size_t cword_len = 0;
  char const *cword = jstring_to_utf8(env, jword, stack_utf8, &cword_len, &heap_alloc);
  if (cword != NULL)
    cdict_find(dict, cword, (int)cword_len, &result);
  free(heap_alloc);
  return result_to_java(env, &result);
}

JNIEXPORT jint JNICALL Java_juloo_cdict_Cdict_freq_1native
  (JNIEnv *_env, jobject _self, jlong dictl, jint index)
{
  cdict_t const *dict = (cdict_t const*)(uintptr_t)dictl;
  if (dict == NULL)
    return 0;
  return cdict_freq(dict, index);
}

JNIEXPORT jstring JNICALL Java_juloo_cdict_Cdict_word_1native
  (JNIEnv *env, jobject _self, jlong dictl, jint index)
{
  cdict_t const *dict = (cdict_t const*)(uintptr_t)dictl;
  char dst[CDICT_WORD_MAX_BYTES];
  if (dict == NULL)
  {
    jchar empty = 0;
    return (*env)->NewString(env, &empty, 0);
  }
  int len = cdict_word(dict, index, dst, CDICT_WORD_MAX_BYTES);
  if (len <= 0)
  {
    jchar empty = 0;
    return (*env)->NewString(env, &empty, 0);
  }
  if (len > CDICT_WORD_MAX_BYTES)
    len = CDICT_WORD_MAX_BYTES;
  // Drop incomplete trailing UTF-8 sequence if truncated at CDICT_WORD_MAX_BYTES.
  int i = len;
  while (i > 0 && ((unsigned char)dst[i - 1] & 0xC0) == 0x80)
    i--;
  if (i > 0)
  {
    unsigned char lead = (unsigned char)dst[i - 1];
    int expected = 1;
    if ((lead & 0x80) == 0) expected = 1;
    else if ((lead & 0xE0) == 0xC0) expected = 2;
    else if ((lead & 0xF0) == 0xE0) expected = 3;
    else if ((lead & 0xF8) == 0xF0) expected = 4;
    if (len - (i - 1) < expected)
      len = i - 1;
  }
  jchar jdst[CDICT_WORD_MAX_BYTES];
  jsize jlen = decode_utf8_to_utf16((uint8_t const*)dst, len, jdst);
  return (*env)->NewString(env, jdst, jlen);
}

JNIEXPORT jintArray JNICALL Java_juloo_cdict_Cdict_suffixes_1native
  (JNIEnv *env, jobject _self, jlong dictl, jobject jresult, jint count)
{
  cdict_t const *dict = (cdict_t const*)(uintptr_t)dictl;
  if (dict == NULL || jresult == NULL || count <= 0)
    return jarray_of_int_array(env, NULL, 0);
  if (count > CDICT_MAX_RESULTS)
    count = CDICT_MAX_RESULTS;
  cdict_result_t result;
  result_of_java(env, jresult, &result);
  int indexes[CDICT_MAX_RESULTS];
  int final_len = cdict_suffixes(dict, &result, indexes, count);
  return jarray_of_int_array(env, indexes, final_len);
}

JNIEXPORT jintArray JNICALL Java_juloo_cdict_Cdict_distance_1native
  (JNIEnv *env, jobject _self, jlong dictl, jstring jword, jint distance,
   jint count)
{
  cdict_t const *dict = (cdict_t const*)(uintptr_t)dictl;
  if (dict == NULL || jword == NULL || distance < 0 || count <= 0)
    return jarray_of_int_array(env, NULL, 0);
  if (count > CDICT_MAX_RESULTS)
    count = CDICT_MAX_RESULTS;
  char stack_utf8[CDICT_STACK_UTF8];
  char *heap_alloc = NULL;
  size_t cword_len = 0;
  char const *cword = jstring_to_utf8(env, jword, stack_utf8, &cword_len, &heap_alloc);
  if (cword == NULL)
    return jarray_of_int_array(env, NULL, 0);
  int indexes[CDICT_MAX_RESULTS];
  int final_len = cdict_distance(dict, cword, (int)cword_len, distance,
      indexes, count);
  free(heap_alloc);
  return jarray_of_int_array(env, indexes, final_len);
}
