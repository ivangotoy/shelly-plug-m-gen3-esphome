// Settings import and export: kinds and the allowlist entry.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
enum class SK : uint8_t { SW, NUM, SEL, TIME, TEXT };
struct SDef {
  const char *key;
  SK kind;
  void *e;  // the entity base class pointer of its kind (switch_::Switch, number::Number, ...)
};
#endif  // PLUG_GLUE_INSIDE
