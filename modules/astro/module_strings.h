static char __module_string_a_name [] MODULE_STRINGS_SECTION = "Name";
static char __module_string_a_value[] MODULE_STRINGS_SECTION = "-e astro";
static char __module_string_b_name [] MODULE_STRINGS_SECTION = "Description";
static char __module_string_b_value[] MODULE_STRINGS_SECTION = 
    "Please write a one-page description for your module here.\n"
    "\n"
    "You may also add some metadata:\n"
;
static char __module_string_c_name [] MODULE_STRINGS_SECTION = "Build date";
static char __module_string_c_value[] MODULE_STRINGS_SECTION = "2026-12-29 15:02:50 UTC";
static char __module_string_d_name [] MODULE_STRINGS_SECTION = "Build user";
static char __module_string_d_value[] MODULE_STRINGS_SECTION = "marco@hp-notebook";

MODULE_STRINGS_START()
    MODULE_STRING(__module_string_a_name, __module_string_a_value)
    MODULE_STRING(__module_string_b_name, __module_string_b_value)
    MODULE_STRING(__module_string_c_name, __module_string_c_value)
    MODULE_STRING(__module_string_d_name, __module_string_d_value)
MODULE_STRINGS_END()
