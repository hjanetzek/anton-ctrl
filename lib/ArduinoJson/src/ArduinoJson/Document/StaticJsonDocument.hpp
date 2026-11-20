// ArduinoJson - arduinojson.org
// Copyright Benoit Blanchon 2014-2020
// MIT License

#pragma once

#include <ArduinoJson/Document/JsonDocument.hpp>

namespace ARDUINOJSON_NAMESPACE {

#ifdef ELECTRA_HOST
// Electra One host build: a slot holds pointers, and is twice the Teensy's
// size with 64-bit pointers, so a capacity written for the unit is scaled
// to hold as many values.
#define ARDUINOJSON_ELECTRA_HOST_SCALE (sizeof(void*) / 4)
#else
#define ARDUINOJSON_ELECTRA_HOST_SCALE 1
#endif

template <size_t desiredCapacity>
class StaticJsonDocument : public JsonDocument {
  static const size_t _capacity = AddPadding<
      Max<1, desiredCapacity * ARDUINOJSON_ELECTRA_HOST_SCALE>::value>::value;

 public:
  StaticJsonDocument() : JsonDocument(_buffer, _capacity) {}

  StaticJsonDocument(const StaticJsonDocument& src)
      : JsonDocument(_buffer, _capacity) {
    set(src);
  }

  template <typename T>
  StaticJsonDocument(const T& src,
                     typename enable_if<IsVisitable<T>::value>::type* = 0)
      : JsonDocument(_buffer, _capacity) {
    set(src);
  }

  // disambiguate
  StaticJsonDocument(VariantRef src) : JsonDocument(_buffer, _capacity) {
    set(src);
  }

  StaticJsonDocument operator=(const StaticJsonDocument& src) {
    set(src);
    return *this;
  }

  template <typename T>
  StaticJsonDocument operator=(const T& src) {
    set(src);
    return *this;
  }

  void garbageCollect() {
    StaticJsonDocument tmp(*this);
    set(tmp);
  }

 private:
  char _buffer[_capacity];
};

}  // namespace ARDUINOJSON_NAMESPACE
