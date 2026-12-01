/* Highlight queries for the query-driven tree-sitter languages.
 *
 * Capture names: @keyword @keyword.control @function @type @constant @variable
 * @string @string.raw @number @comment @operator @none. Later patterns override
 * earlier ones, so each query goes from generic (`(identifier) @variable`) to
 * specific. Comments, numbers, primitive/type identifiers, true/false/null and
 * (for programming languages) anonymous keyword/operator tokens are already
 * colored by the structural base pass in ide_ts.c; queries add what needs
 * context. Every query is compiled by the ide-ts test suite against the
 * installed grammar, so a grammar update that renames a node fails the build
 * tests instead of silently dropping colors. */
#include "ide_ts.h"

#include <string.h>

/* C, Java and Go: the base pass (ide_ts.c) already colors comments, strings,
 * numbers, keywords, operators, primitive types, annotations and the
 * convention fallbacks (UPPER_SNAKE -> constant; for Java PascalCase -> type).
 * These queries add only the context-sensitive roles. */

static const char kQueryC[] =
  "(call_expression function: (identifier) @function)\n"
  "(call_expression function: (field_expression field: (field_identifier) @function))\n"
  "(function_declarator declarator: (identifier) @function)\n"
  "(preproc_def name: (identifier) @constant)\n"
  "(preproc_function_def name: (identifier) @constant)\n"
  "(enumerator name: (identifier) @constant)\n";

static const char kQueryJava[] =
  "(field_access field: (identifier) @variable)\n"
  "((field_access field: (identifier) @constant) (#match? @constant \"^[A-Z][A-Z0-9_]+$\"))\n"
  "(method_declaration name: (identifier) @function)\n"
  "(constructor_declaration name: (identifier) @function)\n"
  "(method_invocation name: (identifier) @function)\n"
  "((method_invocation object: (identifier) @type) (#match? @type \"^[A-Z]\"))\n"
  "(class_declaration name: (identifier) @type)\n"
  "(interface_declaration name: (identifier) @type)\n"
  "(enum_declaration name: (identifier) @type)\n"
  "(record_declaration name: (identifier) @type)\n"
  "(annotation_type_declaration name: (identifier) @type)\n"
  "(enum_constant name: (identifier) @constant)\n"
  "(annotation name: (identifier) @constant)\n"
  "(marker_annotation name: (identifier) @constant)\n"
  "(scoped_identifier name: (identifier) @variable)\n"
  "((scoped_identifier name: (identifier) @type) (#match? @type \"^[A-Z][a-z]\"))\n"
  "(annotation name: (scoped_identifier name: (identifier) @constant))\n"
  "(marker_annotation name: (scoped_identifier name: (identifier) @constant))\n";

static const char kQueryGo[] =
  "(field_declaration name: (field_identifier) @variable)\n"
  "(selector_expression field: (field_identifier) @variable)\n"
  "(call_expression function: (selector_expression field: (field_identifier) @function))\n"
  "(call_expression function: (identifier) @function)\n"
  "(function_declaration name: (identifier) @function)\n"
  "(method_declaration name: (field_identifier) @function)\n"
  "(method_elem name: (field_identifier) @function)\n"
  "(const_spec name: (identifier) @constant)\n";

static const char kQueryRust[] =
  "(identifier) @variable\n"
  "(field_identifier) @variable\n"
  "(shorthand_field_identifier) @variable\n"
  "(lifetime) @type\n"
  "((identifier) @type (#match? @type \"^[A-Z][a-z]\"))\n"
  "((identifier) @constant (#match? @constant \"^[A-Z][A-Z0-9_]+$\"))\n"
  "(scoped_identifier path: (identifier) @type (#match? @type \"^[A-Z]\"))\n"
  "(scoped_identifier name: (identifier) @constant (#match? @constant \"^[A-Z][A-Z0-9_]+$\"))\n"
  "(function_item name: (identifier) @function)\n"
  "(function_signature_item name: (identifier) @function)\n"
  "(call_expression function: (identifier) @function)\n"
  "(call_expression function: (scoped_identifier name: (identifier) @function))\n"
  "(call_expression function: (field_expression field: (field_identifier) @function))\n"
  "(generic_function function: (identifier) @function)\n"
  "(generic_function function: (scoped_identifier name: (identifier) @function))\n"
  "(generic_function function: (field_expression field: (field_identifier) @function))\n"
  "(macro_invocation macro: (identifier) @constant)\n"
  "(macro_invocation macro: (scoped_identifier name: (identifier) @constant))\n"
  "(macro_definition name: (identifier) @constant)\n"
  "(const_item name: (identifier) @constant)\n"
  "(static_item name: (identifier) @constant)\n"
  "(enum_variant name: (identifier) @constant)\n"
  "(boolean_literal) @constant\n"
  "(self) @keyword\n"
  "(mutable_specifier) @keyword\n"
  "(crate) @keyword\n"
  "(super) @keyword\n"
  "(attribute_item) @constant\n"
  "(inner_attribute_item) @constant\n"
  "(string_literal) @string\n"
  "(raw_string_literal) @string.raw\n"
  "(char_literal) @string\n"
  "(integer_literal) @number\n"
  "(float_literal) @number\n";

static const char kQueryCpp[] =
  "(identifier) @variable\n"
  "(field_identifier) @variable\n"
  "(statement_identifier) @variable\n"
  "(namespace_identifier) @type\n"
  "((identifier) @constant (#match? @constant \"^[A-Z][A-Z0-9_]+$\"))\n"
  "(qualified_identifier scope: (namespace_identifier) @type name: (identifier) @constant\n"
  "  (#match? @type \"^[A-Z]\") (#match? @constant \"^[A-Z]\"))\n"
  "(attribute name: (identifier) @constant)\n"
  "(function_declarator declarator: (identifier) @function)\n"
  "(function_declarator declarator: (field_identifier) @function)\n"
  "(function_declarator declarator: (qualified_identifier name: (identifier) @function))\n"
  "(function_declarator declarator: (destructor_name) @function)\n"
  "(function_declarator declarator: (operator_name) @function)\n"
  "(call_expression function: (identifier) @function)\n"
  "(call_expression function: (qualified_identifier name: (identifier) @function))\n"
  "(call_expression function: (field_expression field: (field_identifier) @function))\n"
  "(call_expression function: (template_function name: (identifier) @function))\n"
  "(template_function name: (identifier) @function)\n"
  "(preproc_def name: (identifier) @constant)\n"
  "(preproc_function_def name: (identifier) @constant)\n"
  "(enumerator name: (identifier) @constant)\n"
  "(auto) @keyword\n"
  "(virtual_specifier) @keyword\n"
  "(access_specifier) @keyword\n"
  "(raw_string_literal) @string.raw\n";

static const char kQueryBash[] =
  "(variable_name) @variable\n"
  "(special_variable_name) @variable\n"
  "(command_name) @function\n"
  "(function_definition name: (word) @function)\n"
  "(string) @string\n"
  "(raw_string) @string\n"
  "(ansi_c_string) @string\n"
  "(heredoc_body) @string\n"
  "(regex) @string\n"
  "(simple_expansion (variable_name) @variable)\n"
  "(simple_expansion (special_variable_name) @variable)\n"
  "(expansion (variable_name) @variable)\n"
  "(heredoc_start) @constant\n"
  "(heredoc_end) @constant\n"
  "(test_operator) @operator\n"
  "(file_descriptor) @number\n";

/* Shared by JavaScript, TypeScript and TSX. */
#define JS_COMMON_QUERY \
  "(identifier) @variable\n" \
  "(property_identifier) @variable\n" \
  "(shorthand_property_identifier) @variable\n" \
  "(shorthand_property_identifier_pattern) @variable\n" \
  "(statement_identifier) @variable\n" \
  "(private_property_identifier) @variable\n" \
  "((identifier) @type (#match? @type \"^[A-Z][a-z]\"))\n" \
  "((identifier) @constant (#match? @constant \"^[A-Z][A-Z0-9_]+$\"))\n" \
  "(function_declaration name: (identifier) @function)\n" \
  "(generator_function_declaration name: (identifier) @function)\n" \
  "(method_definition name: (property_identifier) @function)\n" \
  "(call_expression function: (identifier) @function)\n" \
  "(call_expression function: (member_expression property: (property_identifier) @function))\n" \
  "(new_expression constructor: (identifier) @type)\n" \
  "(variable_declarator name: (identifier) @function value: (arrow_function))\n" \
  "(variable_declarator name: (identifier) @function value: (function_expression))\n" \
  "(pair key: (property_identifier) @function value: (arrow_function))\n" \
  "(pair key: (property_identifier) @function value: (function_expression))\n" \
  "(decorator) @constant\n" \
  "(regex) @string\n" \
  "(string) @string\n" \
  "(template_string) @string\n" \
  "(template_substitution (identifier) @variable)\n"

#define JS_ONLY_QUERY \
  "(class_declaration name: (identifier) @type)\n" \
  "(class_heritage (identifier) @type)\n"

#define TS_ONLY_QUERY \
  "(extends_clause value: (identifier) @type)\n" \
  "(enum_declaration name: (identifier) @type)\n" \
  "(enum_assignment name: (property_identifier) @constant)\n" \
  "(method_signature name: (property_identifier) @function)\n" \
  "(accessibility_modifier) @keyword\n" \
  "(override_modifier) @keyword\n"

#define JSX_QUERY \
  "(jsx_opening_element name: (identifier) @type)\n" \
  "(jsx_closing_element name: (identifier) @type)\n" \
  "(jsx_self_closing_element name: (identifier) @type)\n" \
  "(jsx_attribute (property_identifier) @variable)\n"

static const char kQueryJavascript[] = JS_COMMON_QUERY JS_ONLY_QUERY JSX_QUERY;
static const char kQueryTypescript[] = JS_COMMON_QUERY TS_ONLY_QUERY;
static const char kQueryTsx[]        = JS_COMMON_QUERY TS_ONLY_QUERY JSX_QUERY;

static const char kQueryJson[] =
  "(string) @string\n"
  "(pair key: (string) @variable)\n";

static const char kQueryToml[] =
  "(bare_key) @variable\n"
  "(quoted_key) @variable\n"
  "(table (bare_key) @type)\n"
  "(table (dotted_key (bare_key) @type))\n"
  "(table_array_element (bare_key) @type)\n"
  "(table_array_element (dotted_key (bare_key) @type))\n"
  "(string) @string\n"
  "(boolean) @constant\n"
  "(offset_date_time) @number\n"
  "(local_date_time) @number\n"
  "(local_date) @number\n"
  "(local_time) @number\n";

static const char kQueryYaml[] =
  "(block_mapping_pair key: (flow_node (plain_scalar (string_scalar) @variable)))\n"
  "(block_mapping_pair key: (flow_node (double_quote_scalar) @variable))\n"
  "(block_mapping_pair key: (flow_node (single_quote_scalar) @variable))\n"
  "(flow_pair key: (flow_node (plain_scalar (string_scalar) @variable)))\n"
  "(double_quote_scalar) @string\n"
  "(single_quote_scalar) @string\n"
  "(block_scalar) @string\n"
  "(integer_scalar) @number\n"
  "(float_scalar) @number\n"
  "(boolean_scalar) @constant\n"
  "(null_scalar) @constant\n"
  "(anchor) @constant\n"
  "(alias) @constant\n"
  "(tag) @type\n";

static const char kQueryCss[] =
  "(tag_name) @type\n"
  "(class_name) @type\n"
  "(id_name) @constant\n"
  "(namespace_name) @type\n"
  "(property_name) @variable\n"
  "(feature_name) @variable\n"
  "(attribute_name) @variable\n"
  "(function_name) @function\n"
  "(at_keyword) @keyword\n"
  "[\"@import\" \"@media\" \"@charset\" \"@namespace\" \"@supports\" \"@keyframes\" \"and\" \"or\" \"not\" \"only\"] @keyword\n"
  "(keyframes_name) @type\n"
  "(important) @keyword\n"
  "(color_value) @number\n"
  "(unit) @number\n"
  "(string_value) @string\n"
  "(pseudo_class_selector (class_name) @function)\n"
  "(pseudo_element_selector (tag_name) @function)\n";

static const char kQueryHtml[] =
  "(tag_name) @type\n"
  "(erroneous_end_tag_name) @type\n"
  "(attribute_name) @variable\n"
  "(attribute_value) @string\n"
  "(quoted_attribute_value) @string\n"
  "(doctype) @keyword\n"
  "(entity) @constant\n"
  "[\"<\" \">\" \"</\" \"/>\" \"<!\"] @operator\n";

static const char kQueryLua[] =
  "(identifier) @variable\n"
  "((identifier) @constant (#match? @constant \"^[A-Z][A-Z0-9_]+$\"))\n"
  "((identifier) @keyword (#eq? @keyword \"self\"))\n"
  "(function_call name: (identifier) @function)\n"
  "(function_call name: (dot_index_expression field: (identifier) @function))\n"
  "(function_call name: (method_index_expression method: (identifier) @function))\n"
  "(function_declaration name: (identifier) @function)\n"
  "(function_declaration name: (dot_index_expression field: (identifier) @function))\n"
  "(function_declaration name: (method_index_expression method: (identifier) @function))\n"
  "(string) @string\n"
  "(hash_bang_line) @comment\n";

static const char kQueryM68k[] =
  "(symbol) @variable\n"
  "((symbol) @constant (#match? @constant \"^[A-Z][A-Z0-9_]+$\"))\n"
  "(label name: (symbol) @function)\n"
  "(external_label name: (symbol) @function)\n"
  "(macro_definition name: (symbol) @function)\n"
  "(macro_call name: (symbol) @function)\n"
  "(symbol_definition name: (symbol) @constant)\n"
  "(symbol_assignment name: (symbol) @constant)\n"
  "(offset_definition name: (symbol) @constant)\n"
  "(register_definition name: (symbol) @constant)\n"
  "(register_list_definition name: (symbol) @constant)\n"
  "(instruction_mnemonic) @keyword\n"
  "((instruction_mnemonic) @keyword.control\n"
  "  (#match? @keyword.control \"^[jJ]?([bB](ra|sr|hi|ls|cc|hs|cs|lo|ne|eq|vc|vs|pl|mi|ge|lt|gt|le)|[dD][bB][a-zA-Z]+|[jJ](mp|sr)|[rR](ts|te|tr|td|tm)|[tT]rap[a-zA-Z]*|[sS]top|[iI]llegal|[nN]op|[B](RA|SR|HI|LS|CC|HS|CS|LO|NE|EQ|VC|VS|PL|MI|GE|LT|GT|LE)|[J](MP|SR)|[R](TS|TE|TR|TD|TM)|[T]RAP[A-Z]*|[S]TOP|[I]LLEGAL|[N]OP)$\"))\n"
  "(directive_mnemonic) @keyword\n"
  "(control_mnemonic) @keyword.control\n"
  "[ (data_register) (address_register) (float_register) (named_register) (register_number) ] @type\n"
  "[ (size) (section_type) (memory_type) ] @type\n"
  "[ (reptn) (carg) (narg) (macro_arg) (option) (pc) ] @constant\n"
  "(interpolated) @variable\n"
  "[ (path) (string_literal) ] @string\n"
  "[ (decimal_literal) (hexadecimal_literal) (octal_literal) (binary_literal) ] @number\n"
  "(comment) @comment\n"
  "[ (operator) \"=\" \"#\" \":\" \"::\" ] @operator\n";

static const char kQuerySystemverilog[] =
  "(simple_identifier) @variable\n"
  "((simple_identifier) @constant (#match? @constant \"^[A-Z][A-Z0-9_]+$\"))\n"
  "[ (always_keyword) (case_keyword) \"foreach\" \"forever\" \"wait\"\n"
  "  \"fork\" \"join\" \"join_any\" \"join_none\" \"disable\" \"endcase\" ] @keyword.control\n"
  "[ (module_keyword) (port_direction) (edge_identifier) (lifetime)\n"
  "  (random_qualifier) (class_item_qualifier) (unique_priority) (bins_keyword) ] @keyword\n"
  "[ \"`include\" \"`define\" \"`ifdef\" \"`ifndef\" \"`elsif\" \"`else\" \"`endif\" \"`undef\"\n"
  "  \"`timescale\" \"`default_nettype\" \"`unconnected_drive\" \"`line\" \"`begin_keywords\"\n"
  "  \"`pragma\" \"`__FILE__\" \"`__LINE__\" (resetall_compiler_directive)\n"
  "  (undefineall_compiler_directive) (celldefine_compiler_directive)\n"
  "  (endcelldefine_compiler_directive) (endkeywords_directive) ] @keyword\n"
  "(text_macro_definition (text_macro_name (simple_identifier) @constant))\n"
  "(text_macro_usage) @constant\n"
  "[ (integer_vector_type) (integer_atom_type) (non_integer_type) (net_type)\n"
  "  \"string\" \"event\" \"signed\" \"unsigned\" \"chandle\" \"void'\" ] @type\n"
  "(data_type (simple_identifier) @type)\n"
  "(type_declaration type_name: (simple_identifier) @type)\n"
  "(type_assignment name: (simple_identifier) @type)\n"
  "(net_declaration (simple_identifier) @type)\n"
  "(net_port_type (simple_identifier) @type)\n"
  "(enum_base_type (simple_identifier) @type)\n"
  "(class_type (simple_identifier) @type)\n"
  "(class_declaration name: (simple_identifier) @type)\n"
  "(interface_class_declaration name: (simple_identifier) @type)\n"
  "(interface_nonansi_header name: (simple_identifier) @type)\n"
  "(interface_ansi_header name: (simple_identifier) @type)\n"
  "(interface_port_header interface_name: (simple_identifier) @type modport_name: (simple_identifier) @type)\n"
  "(package_declaration name: (simple_identifier) @type)\n"
  "(package_scope (simple_identifier) @type)\n"
  "(module_instantiation instance_type: (simple_identifier) @type)\n"
  "(interface_instantiation instance_type: (simple_identifier) @type)\n"
  "(program_instantiation instance_type: (simple_identifier) @type)\n"
  "(checker_instantiation instance_type: (simple_identifier) @type)\n"
  "(module_nonansi_header name: (simple_identifier) @function)\n"
  "(module_ansi_header name: (simple_identifier) @function)\n"
  "(program_nonansi_header name: (simple_identifier) @function)\n"
  "(program_ansi_header name: (simple_identifier) @function)\n"
  "(checker_declaration name: (simple_identifier) @function)\n"
  "(function_body_declaration name: (simple_identifier) @function)\n"
  "(task_body_declaration name: (simple_identifier) @function)\n"
  "(function_prototype name: (simple_identifier) @function)\n"
  "(task_prototype name: (simple_identifier) @function)\n"
  "(tf_call (hierarchical_identifier (simple_identifier) @function))\n"
  "[ (system_tf_identifier) \"$fatal\" \"$error\" \"$warning\" \"$info\" \"$stop\" \"$finish\" \"$exit\" ] @function\n"
  "(enum_name_declaration (simple_identifier) @constant)\n"
  "(param_assignment (simple_identifier) @constant)\n"
  "(named_parameter_assignment (simple_identifier) @constant)\n"
  "(attribute_instance (attr_spec (simple_identifier) @constant))\n"
  "(time_unit) @constant\n"
  "(quoted_string) @string\n"
  "[ (integral_number) (unbased_unsized_literal) (unsigned_number) ] @number\n"
  "[ (one_line_comment) (block_comment) ] @comment\n"
  "[ (assignment_operator) (unary_operator) (inc_or_dec_operator) (stream_operator)\n"
  "  (event_trigger) \"@\" \"#\" \"##\" \"->\" \"->>\" \"|->\" \"|=>\" ] @operator\n";

const char *
ide_ts_query_source(IdeTsLang lang)
{
  switch (lang) {
    case IDE_TS_LANG_C:             return kQueryC;
    case IDE_TS_LANG_JAVA:          return kQueryJava;
    case IDE_TS_LANG_GO:            return kQueryGo;
    case IDE_TS_LANG_RUST:          return kQueryRust;
    case IDE_TS_LANG_CPP:           return kQueryCpp;
    case IDE_TS_LANG_BASH:          return kQueryBash;
    case IDE_TS_LANG_JAVASCRIPT:    return kQueryJavascript;
    case IDE_TS_LANG_TYPESCRIPT:    return kQueryTypescript;
    case IDE_TS_LANG_TSX:           return kQueryTsx;
    case IDE_TS_LANG_JSON:          return kQueryJson;
    case IDE_TS_LANG_TOML:          return kQueryToml;
    case IDE_TS_LANG_YAML:          return kQueryYaml;
    case IDE_TS_LANG_CSS:           return kQueryCss;
    case IDE_TS_LANG_HTML:          return kQueryHtml;
    case IDE_TS_LANG_LUA:           return kQueryLua;
    case IDE_TS_LANG_M68K:          return kQueryM68k;
    case IDE_TS_LANG_SYSTEMVERILOG: return kQuerySystemverilog;
    default:                        return NULL;
  }
}
