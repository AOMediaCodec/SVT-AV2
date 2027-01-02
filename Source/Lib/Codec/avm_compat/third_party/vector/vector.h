/*
The MIT License(MIT)
Copyright(c) 2016 Peter Goldsborough

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files(the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
the Software, and to permit persons to whom the Software is furnished to do so,
subject to the following conditions :

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
*/
/* clang-format off */
#ifndef VECTOR_H
#define VECTOR_H

#include <stdbool.h>
#include <stddef.h>

/***** DEFINITIONS *****/

#define VECTOR_MINIMUM_CAPACITY 2
#define VECTOR_GROWTH_FACTOR 2
#define VECTOR_SHRINK_THRESHOLD (1 / 4)

#define VECTOR_ERROR -1
#define VECTOR_SUCCESS 0

#define VECTOR_UNINITIALIZED NULL
#define VECTOR_INITIALIZER \
  { 0, 0, 0, VECTOR_UNINITIALIZED }

/***** STRUCTURES *****/

typedef struct Vector {
  size_t size;
  size_t capacity;
  size_t element_size;

  void *data;
} Vector;

typedef struct Iterator {
  void *pointer;
  size_t element_size;
} Iterator;

/***** METHODS *****/

/* Constructor */
int svt_aom_vector_setup(Vector *vector, size_t capacity, size_t element_size);
#define avm_vector_setup(...) svt_aom_vector_setup(__VA_ARGS__)

/* Copy Constructor */
int svt_aom_vector_copy(Vector *destination, Vector *source);
#define avm_vector_copy(...) svt_aom_vector_copy(__VA_ARGS__)

/* Copy Assignment */
int svt_aom_vector_copy_assign(Vector *destination, Vector *source);
#define avm_vector_copy_assign(...) svt_aom_vector_copy_assign(__VA_ARGS__)

/* Move Constructor */
int svt_aom_vector_move(Vector *destination, Vector *source);
#define avm_vector_move(...) svt_aom_vector_move(__VA_ARGS__)

/* Move Assignment */
int svt_aom_vector_move_assign(Vector *destination, Vector *source);
#define avm_vector_move_assign(...) svt_aom_vector_move_assign(__VA_ARGS__)

int svt_aom_vector_swap(Vector *destination, Vector *source);
#define avm_vector_swap(...) svt_aom_vector_swap(__VA_ARGS__)

/* Destructor */
int svt_aom_vector_destroy(Vector *vector);
#define avm_vector_destroy(...) svt_aom_vector_destroy(__VA_ARGS__)

/* Insertion */
int svt_aom_vector_push_back(Vector *vector, void *element);
#define avm_vector_push_back(...) svt_aom_vector_push_back(__VA_ARGS__)
int svt_aom_vector_push_front(Vector *vector, void *element);
#define avm_vector_push_front(...) svt_aom_vector_push_front(__VA_ARGS__)
int svt_aom_vector_insert(Vector *vector, size_t index, void *element);
#define avm_vector_insert(...) svt_aom_vector_insert(__VA_ARGS__)
int svt_aom_vector_assign(Vector *vector, size_t index, void *element);
#define avm_vector_assign(...) svt_aom_vector_assign(__VA_ARGS__)

/* Deletion */
int svt_aom_vector_pop_back(Vector *vector);
#define avm_vector_pop_back(...) svt_aom_vector_pop_back(__VA_ARGS__)
int svt_aom_vector_pop_front(Vector *vector);
#define avm_vector_pop_front(...) svt_aom_vector_pop_front(__VA_ARGS__)
int svt_aom_vector_erase(Vector *vector, size_t index);
#define avm_vector_erase(...) svt_aom_vector_erase(__VA_ARGS__)
int svt_aom_vector_clear(Vector *vector);
#define avm_vector_clear(...) svt_aom_vector_clear(__VA_ARGS__)

/* Lookup */
void *svt_aom_vector_get(Vector *vector, size_t index);
#define avm_vector_get(...) svt_aom_vector_get(__VA_ARGS__)
const void *svt_aom_vector_const_get(const Vector *vector, size_t index);
#define avm_vector_const_get(...) svt_aom_vector_const_get(__VA_ARGS__)
void *svt_aom_vector_front(Vector *vector);
#define avm_vector_front(...) svt_aom_vector_front(__VA_ARGS__)
void *svt_aom_vector_back(Vector *vector);
#define avm_vector_back(...) svt_aom_vector_back(__VA_ARGS__)
#define VECTOR_GET_AS(type, avm_vector_pointer, index) \
  *((type *)avm_vector_get((avm_vector_pointer), (index)))

/* Information */
bool svt_aom_vector_is_initialized(const Vector *vector);
#define avm_vector_is_initialized(...) svt_aom_vector_is_initialized(__VA_ARGS__)
size_t svt_aom_vector_byte_size(const Vector *vector);
#define avm_vector_byte_size(...) svt_aom_vector_byte_size(__VA_ARGS__)
size_t svt_aom_vector_free_space(const Vector *vector);
#define avm_vector_free_space(...) svt_aom_vector_free_space(__VA_ARGS__)
bool svt_aom_vector_is_empty(const Vector *vector);
#define avm_vector_is_empty(...) svt_aom_vector_is_empty(__VA_ARGS__)

/* Memory management */
int svt_aom_vector_resize(Vector *vector, size_t new_size);
#define avm_vector_resize(...) svt_aom_vector_resize(__VA_ARGS__)
int svt_aom_vector_reserve(Vector *vector, size_t minimum_capacity);
#define avm_vector_reserve(...) svt_aom_vector_reserve(__VA_ARGS__)
int svt_aom_vector_shrink_to_fit(Vector *vector);
#define avm_vector_shrink_to_fit(...) svt_aom_vector_shrink_to_fit(__VA_ARGS__)

/* Iterators */
Iterator svt_aom_vector_begin(Vector *vector);
#define avm_vector_begin(...) svt_aom_vector_begin(__VA_ARGS__)
Iterator svt_aom_vector_end(Vector *vector);
#define avm_vector_end(...) svt_aom_vector_end(__VA_ARGS__)
Iterator svt_aom_vector_iterator(Vector *vector, size_t index);
#define avm_vector_iterator(...) svt_aom_vector_iterator(__VA_ARGS__)

void *svt_aom_iterator_get(Iterator *iterator);
#define avm_iterator_get(...) svt_aom_iterator_get(__VA_ARGS__)
#define ITERATOR_GET_AS(type, iterator) *((type *)avm_iterator_get((iterator)))

int svt_aom_iterator_erase(Vector *vector, Iterator *iterator);
#define avm_iterator_erase(...) svt_aom_iterator_erase(__VA_ARGS__)

void svt_aom_iterator_increment(Iterator *iterator);
#define avm_iterator_increment(...) svt_aom_iterator_increment(__VA_ARGS__)
void svt_aom_iterator_decrement(Iterator *iterator);
#define avm_iterator_decrement(...) svt_aom_iterator_decrement(__VA_ARGS__)

void *svt_aom_iterator_next(Iterator *iterator);
#define avm_iterator_next(...) svt_aom_iterator_next(__VA_ARGS__)
void *svt_aom_iterator_previous(Iterator *iterator);
#define avm_iterator_previous(...) svt_aom_iterator_previous(__VA_ARGS__)

bool svt_aom_iterator_equals(Iterator *first, Iterator *second);
#define avm_iterator_equals(...) svt_aom_iterator_equals(__VA_ARGS__)
bool svt_aom_iterator_is_before(Iterator *first, Iterator *second);
#define avm_iterator_is_before(...) svt_aom_iterator_is_before(__VA_ARGS__)
bool svt_aom_iterator_is_after(Iterator *first, Iterator *second);
#define avm_iterator_is_after(...) svt_aom_iterator_is_after(__VA_ARGS__)

size_t svt_aom_iterator_index(Vector *vector, Iterator *iterator);
#define avm_iterator_index(...) svt_aom_iterator_index(__VA_ARGS__)

#define VECTOR_FOR_EACH(avm_vector_pointer, iterator_name)               \
  for (Iterator(iterator_name) = avm_vector_begin((avm_vector_pointer)), \
      end = avm_vector_end((avm_vector_pointer));                        \
       !avm_iterator_equals(&(iterator_name), &end);                     \
       avm_iterator_increment(&(iterator_name)))

#endif /* VECTOR_H */
