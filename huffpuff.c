/*
    This file is part of huffpuff.

    huffpuff is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    huffpuff is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with huffpuff.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <stdint.h>
#include <sys/stat.h>
#include "huffpuff.h"
#include "charmap.h"

static void *resize(void *p, size_t size)
{
    void *result = realloc(p, size);
    if (!result) {
        fprintf(stderr, "huffpuff: out of memory\n");
        exit(EXIT_FAILURE);
    }
    return result;
}

/**
 * Creates a Huffman node.
 * @param symbol The symbol that this node represents, or -1 if it's not a leaf node
 * @param weight The weight of this node
 * @param left The node's left child
 * @param right The node's right child
 * @return The new node
 */
huffman_node_t *huffman_create_node(int symbol, size_t weight, huffman_node_t *left, huffman_node_t *right)
{
    huffman_node_t *node = resize(NULL, sizeof(*node));
    node->symbol = symbol;
    node->weight = weight;
    node->left = left;
    node->right = right;
    return node;
}

/**
 * Deletes a Huffman node (tree) recursively.
 * @param node The node to delete
 */
void huffman_delete_node(huffman_node_t *node)
{
    if (node == 0)
        return;
    if (node->symbol == -1) {
        huffman_delete_node(node->left);
        huffman_delete_node(node->right);
    }
    free(node);
}

/**
 * Generates codes for a Huffman node (tree) recursively.
 * @param node Node
 * @param length Current length (in bits)
 * @param code Current code
 */
static void huffman_generate_codes(huffman_node_t *node, int length, unsigned long long code)
{
    if (!node)
        return;
    if (length > 64) {
        fprintf(stderr, "huffpuff: code exceeds 64 bits\n");
        exit(EXIT_FAILURE);
    }
    node->code.length = length;
    node->code.code = code;
    if (node->symbol == -1) {
        length++;
        code <<= 1;
        huffman_generate_codes(node->left, length, code);
        code |= 1;
        huffman_generate_codes(node->right, length, code);
    }
}

/**
 * Builds a Huffman tree from an array of leafnodes with weights set.
 * @param nodes Array of Huffman leafnodes
 * @param nodecount Number of nodes in the array
 * @return Root of the resulting tree
 */
huffman_node_t *huffman_build_tree(huffman_node_t **nodes, int nodecount)
{
    huffman_node_t *n;
    huffman_node_t *n1;
    huffman_node_t *n2;
    huffman_node_t *root;
    int i, j, k;
    if (nodecount == 0)
        return 0;
    for (i=nodecount-1; i>0; i--) {
        /* Sort nodes based on frequency using simple bubblesort */
        for (j=i; j>0; j--) {
            for (k=0; k<j; k++) {
                if (nodes[k]->weight < nodes[k+1]->weight) {
                    n = nodes[k+1];
                    nodes[k+1] = nodes[k];
                    nodes[k] = n;
                }
            }
        }
        /* Combine nodes with two lowest frequencies */
        n1 = nodes[i];
        n2 = nodes[i-1];
        nodes[i-1] = huffman_create_node(/*symbol=*/-1, n1->weight+n2->weight, n1, n2);
    }
    root = nodes[0];
    /* Generate Huffman codes from tree. */
    huffman_generate_codes(root, /*length=*/0, /*code=*/0);
    return root;
}

/* Traverse in breadth-first order. A binary tree with at most 256
   leaves has at most 511 nodes. */
static void write_huffman_codes(FILE *out, const huffman_node_t *root,
                                const unsigned char *charmap,
                                const char *label_prefix)
{
    if (!root)
        return;
    const huffman_node_t *queue[511] = {root};
    size_t end = 1;
    for (size_t i = 0; i < end; ++i) {
        const huffman_node_t *node = queue[i];
        if (node != root)
            fprintf(out, "%snode_%llu_%d: ", label_prefix,
                    node->code.code, node->code.length);
        if (node->symbol != -1) {
            fprintf(out, ".db $00, $%.2X\n", charmap[node->symbol]);
        } else {
            fprintf(out, ".db %snode_%llu_%d-$, %snode_%llu_%d-$+1\n",
                    label_prefix, node->left->code.code, node->left->code.length,
                    label_prefix, node->right->code.code, node->right->code.length);
            queue[end++] = node->left;
            queue[end++] = node->right;
        }
    }
}

/* A linked list of text strings. */
struct string_list {
    struct string_list *next;
    unsigned char *text;
    unsigned char *huff_data;
    size_t huff_size;
};

typedef struct string_list string_list_t;

/* The end-of-string token. */
#define STRING_SEPARATOR 0x0A

static int read_char(FILE *in)
{
    int c = fgetc(in);
    if (c == '\r') {
        int next = fgetc(in);
        if (next != '\n' && next != EOF)
            ungetc(next, in);
        return STRING_SEPARATOR;
    }
    return c;
}

/**
 * Reads strings from a file and computes the frequencies of the characters.
 * @param in File to read from
 * @param freq Where to store computed frequencies
 * @param total_length If not NULL, the total number of characters is stored here
 * @return The resulting list of strings
 */
static string_list_t *read_strings(FILE *in, int ignore_case, size_t *freq,
                                   size_t *total_length, size_t *string_count)
{
    unsigned char *buf;
    string_list_t *head;
    string_list_t **nextp;
    size_t max_len;
    size_t i;
    if (string_count)
        *string_count = 0;

    /* Zap frequency counts. */
    for (i = 0; i < 256; i++)
        freq[i] = 0;

    /* Read strings and count character frequencies as we go. */
    head = NULL;
    nextp = &head;
    max_len = 64;
    buf = resize(NULL, max_len);
    if (total_length)
        *total_length = 0;
    while (!feof(in) && !ferror(in)) {
        /* Read one string (all chars until STRING_SEPARATOR) into temp buffer */
        int c;
        int in_comment = 0;
        i = 0;
        while ((c = read_char(in)) != EOF && c != STRING_SEPARATOR) {
            if (in_comment)
                continue;
            if (c == 0) {
                fprintf(stderr, "huffpuff: unexpected NUL byte in text input\n");
                exit(EXIT_FAILURE);
            }
            if (c == '\\') {
                /* Check for line escape */
                int d;
                d = read_char(in);
                if (d == STRING_SEPARATOR) {
                    continue;
                } else if (d == '#') {
                    c = '#';
                } else {
                    if (d != EOF)
                        ungetc(d, in);
                }
            } else if ((i == 0) && (c == '#')) {
                in_comment = 1;
                continue;
            }
            if (i == max_len) {
                /* Allocate larger buffer */
                if (max_len > SIZE_MAX / 2) {
                    fprintf(stderr, "huffpuff: string too long\n");
                    exit(EXIT_FAILURE);
                }
                max_len *= 2;
                buf = resize(buf, max_len);
            }
            if (ignore_case && (c >= 'A') && (c <= 'Z'))
                c += 0x20;
            buf[i++] = (unsigned char)c;
            freq[c]++;
        }

        if (i > 0) {
            /* Add string to list */
            string_list_t *lst = resize(NULL, sizeof(*lst));
            lst->text = resize(NULL, i + 1);
            lst->huff_data = 0;
            lst->huff_size = 0;
            memcpy(lst->text, buf, i);
            lst->text[i] = 0;
            lst->next = NULL;
            *nextp = lst;
            nextp = &(lst->next);
            if (total_length)
                *total_length = *total_length + i;
            if (string_count)
                *string_count = *string_count + 1;
        }
    }
    free(buf);
    return head;
}

/**
 * Encodes the given list of strings.
 * @param head Head of list of strings to encode
 * @param codes Mapping from character to Huffman node
 * @return The size of the encoded string data
 */
static size_t encode_strings(string_list_t *head, huffman_node_t * const *codes,
                             int append_byte)
{
    size_t total = 0;
    for (string_list_t *str = head; str; str = str->next) {
        size_t capacity = 0;
        size_t bits = 0;
        for (const unsigned char *p = str->text; *p || append_byte >= 0; ++p) {
            int symbol = *p ? *p : append_byte;
            const struct huffman_code *code = &codes[symbol]->code;
            for (int bit = code->length - 1; bit >= 0; --bit) {
                if (bits / 8 == capacity) {
                    capacity = capacity ? capacity * 2 : 128;
                    str->huff_data = resize(str->huff_data, capacity);
                }
                if (bits % 8 == 0)
                    str->huff_data[bits / 8] = 0;
                if ((code->code >> bit) & 1)
                    str->huff_data[bits / 8] |= (unsigned char)(0x80u >> (bits % 8));
                ++bits;
            }
            if (!*p)
                break; /* appended byte */
        }
        str->huff_size = (bits + 7) / 8;
        total += str->huff_size;
    }
    return total;
}

/* Verify each decoded symbol, including the optional terminator. */
static int verify_data_integrity(const string_list_t *head,
                                 const huffman_node_t *root, int append_byte)
{
    for (const string_list_t *str = head; str; str = str->next) {
        size_t bit = 0;
        for (const unsigned char *p = str->text; *p || append_byte >= 0; ++p) {
            const huffman_node_t *node = root;
            while (node->symbol == -1) {
                if (bit / 8 >= str->huff_size)
                    return 0;
                int right = str->huff_data[bit / 8] & (0x80 >> (bit % 8));
                node = right ? node->right : node->left;
                ++bit;
            }
            if (node->symbol != (*p ? *p : append_byte))
                return 0;
            if (!*p)
                break;
        }
    }
    return 1;
}

static void write_huffman_strings(FILE *out, const string_list_t *head,
                                  const char *label_prefix)
{
    size_t id = 0;
    for (const string_list_t *str = head; str; str = str->next) {
        const char *text = (const char *)str->text;
        int shorten = strlen(text) >= 40;
        fprintf(out, "%sString%zu: ; \"%.*s%s\"\n", label_prefix, id++,
                shorten ? 37 : 39, text, shorten ? "..." : "");
        for (size_t i = 0; i < str->huff_size; ++i) {
            fprintf(out, "%s$%02X", i % 16 ? "," : ".db ", str->huff_data[i]);
            if (i % 16 == 15 || i + 1 == str->huff_size)
                fputc('\n', out);
        }
    }
}

/**
 * Destroys a string list.
 * @param lst The list to destroy
 */
static void destroy_string_list(string_list_t *lst)
{
    string_list_t *tmp;
    for ( ; lst != 0; lst = tmp) {
        tmp = lst->next;
        free(lst->text);
        free(lst->huff_data);
        free(lst);
    }
}

static char program_version[] = "huffpuff 1.0.6";

/* Prints usage message and exits. */
static void usage(void)
{
    printf(
        "Usage: huffpuff [--character-map=FILE]\n"
        "                [--table-output=FILE] [--data-output=FILE]\n"
        "                [--table-label=LABEL] [--node-label-prefix=PREFIX]\n"
        "                [--string-label-prefix=PREFIX]\n"
        "                [--generate-string-table] [--append-byte=VALUE]\n"
        "                [--ignore-case] [--verbose]\n"
        "                [--help] [--usage] [--version]\n"
        "                FILE\n");
    exit(0);
}

/* Prints help message and exits. */
static void help(void)
{
    printf("Usage: huffpuff [OPTION...] FILE\n"
           "huffpuff encodes strings using Huffman compression.\n\n"
           "Options:\n\n"
           "  --character-map=FILE            Transform characters according to the rules in FILE before encoding\n"
           "  --table-output=FILE             Store Huffman decoder table definition in FILE\n"
           "  --data-output=FILE              Store Huffman string data definition in FILE\n"
           "  --table-label=LABEL             Create symbolic label LABEL for decoder table definition\n"
           "  --node-label-prefix=PREFIX      Prefix symbolic labels in decoder table definition by PREFIX\n"
           "  --string-label-prefix=PREFIX    Prefix symbolic labels in data definition by PREFIX\n"
           "  --generate-string-table         Generate string pointer table\n"
           "  --string-table-label=LABEL      Create symbolic label LABEL for string pointer table definition\n"
           "  --append-byte=VALUE             Append VALUE to every string before encoding\n"
           "  --ignore-case                   Convert characters to lower-case before processing\n"
           "  --verbose                       Print progress information to standard output\n"
           "  --help                          Give this help list\n"
           "  --usage                         Give a short usage message\n"
           "  --version                       Print program version\n");
    exit(0);
}

/* Prints version and exits. */
static void version(void)
{
    printf("%s\n", program_version);
    exit(0);
}

/**
 * Program entrypoint.
 */
static int same_file(const char *a, const char *b)
{
    struct stat src, dst;
    return a && b && (!strcmp(a, b) ||
        (stat(a, &src) == 0 && stat(b, &dst) == 0 &&
         src.st_dev == dst.st_dev && src.st_ino == dst.st_ino));
}

static int close_output(FILE *fp)
{
    int failed = ferror(fp);
    return fclose(fp) == 0 && !failed;
}

int main(int argc, char **argv)
{
    size_t char_count;
    size_t string_count;
    size_t encoded_size;
    unsigned char charmap[256];
    size_t frequencies[256];
    huffman_node_t *leaf_nodes[256];
    huffman_node_t *code_nodes[256];
    huffman_node_t *root;
    int symbol_count;
    string_list_t *strings;
    FILE *input;
    FILE *table_output;
    FILE *data_output;
    int append_byte = -1;
    int ignore_case = 0;
    const char *input_filename = 0;
    const char *charmap_filename = 0;
    const char *table_output_filename = "huffpuff.tab.asm";
    const char *data_output_filename = "huffpuff.dat.asm";
    const char *table_label = "";
    const char *node_label_prefix = "";
    const char *string_table_label = "";
    const char *string_label_prefix = "";
    int generate_string_table = 0;
    int verbose = 0;

    /* Process arguments. */
    {
        for (int i = 1; i < argc; ++i) {
            const char *p = argv[i];
            if (!strncmp("--", p, 2)) {
                const char *opt = &p[2];
                if (!strncmp("character-map=", opt, 14)) {
                    charmap_filename = &opt[14];
                } else if (!strncmp("table-output=", opt, 13)) {
                    table_output_filename = &opt[13];
                } else if (!strncmp("data-output=", opt, 12)) {
                    data_output_filename = &opt[12];
                } else if (!strncmp("table-label=", opt, 12)) {
                    table_label = &opt[12];
                } else if (!strncmp("node-label-prefix=", opt, 18)) {
                    node_label_prefix = &opt[18];
                } else if (!strncmp("string-label-prefix=", opt, 20)) {
                    string_label_prefix = &opt[20];
                    generate_string_table = 1;
                } else if (!strcmp("generate-string-table", opt)) {
                    generate_string_table = 1;
                } else if (!strncmp("string-table-label=", opt, 19)) {
                    string_table_label = &opt[19];
                    generate_string_table = 1;
                } else if (!strncmp("append-byte=", opt, 12)) {
                    char *end;
                    errno = 0;
                    long value = strtol(&opt[12], &end, 0);
                    if (errno == ERANGE || end == &opt[12] || *end || value < 0 || value > 255) {
                        fprintf(stderr, "huffpuff: --append-byte: value must be in range 0..255\n");
                        return(-1);
                    }
                    append_byte = (int)value;
                } else if (!strcmp("ignore-case", opt)) {
                    ignore_case = 1;
                } else if (!strcmp("verbose", opt)) {
                    verbose = 1;
                } else if (!strcmp("help", opt)) {
                    help();
                } else if (!strcmp("usage", opt)) {
                    usage();
                } else if (!strcmp("version", opt)) {
                    version();
                } else {
                    fprintf(stderr, "huffpuff: unrecognized option `%s'\n"
			    "Try `huffpuff --help' or `huffpuff --usage' for more information.\n", p);
                    return(-1);
                }
            } else if (input_filename) {
                fprintf(stderr, "huffpuff: expected at most one input file\n");
                return EXIT_FAILURE;
            } else {
                input_filename = p;
            }
        }
    }

    if (same_file(table_output_filename, data_output_filename) ||
        same_file(table_output_filename, input_filename) ||
        same_file(data_output_filename, input_filename) ||
        same_file(table_output_filename, charmap_filename) ||
        same_file(data_output_filename, charmap_filename)) {
        fprintf(stderr, "huffpuff: input and output files must be distinct\n");
        return EXIT_FAILURE;
    }

    /* Set default character mapping f(c)=c */
    {
        int i;
        for (i=0; i<256; i++)
            charmap[i] = (unsigned char)i;
    }

    if (charmap_filename) {
        if (verbose)
            fprintf(stdout, "reading character map\n");
        if (!charmap_parse(charmap_filename, charmap)) {
            fprintf(stderr, "error: failed to parse character map `%s'\n",
                    charmap_filename);
            return(-1);
        }
    }

    if (input_filename) {
        input = fopen(input_filename, "rt");
        if (!input) {
            fprintf(stderr, "error: failed to open `%s' for reading\n",
                    input_filename);
            return(-1);
        }
    } else {
        input = stdin;
    }

    /* Read strings to encode. */
    if (verbose)
        fprintf(stdout, "reading strings\n");
    strings = read_strings(input, ignore_case, frequencies, &char_count, &string_count);
    int read_error = ferror(input);
    if (fclose(input) != 0 || read_error) {
        fprintf(stderr, "huffpuff: failed to read input\n");
        destroy_string_list(strings);
        return EXIT_FAILURE;
    }

    /* Create Huffman leaf nodes. */
    if (verbose)
        fprintf(stdout, "creating Huffman leaf nodes\n");
    symbol_count = 0;
    {
        int i;
        if (append_byte != -1)
            frequencies[append_byte] += string_count;
        for (i=0; i<256; i++) {
            if (frequencies[i] > 0) {
                huffman_node_t *node;
                node = huffman_create_node(
                    /*symbol=*/i, /*weight=*/frequencies[i],
                    /*left=*/NULL, /*right=*/NULL);
                leaf_nodes[symbol_count++] = node;
                code_nodes[i] = node;
            } else {
                code_nodes[i] = 0;
            }
        }
    }
    if (verbose)
        fprintf(stdout, "  number of symbols: %d\n", symbol_count);

    /* Build the Huffman tree. */
    if (verbose)
        fprintf(stdout, "Building the Huffman tree\n");
    root = huffman_build_tree(leaf_nodes, symbol_count);

    /* Huffman-encode strings. */
    if (verbose)
        fprintf(stdout, "encoding strings\n");
    encoded_size = encode_strings(strings, code_nodes, append_byte);

    /* Sanity check */
    if (verbose)
        fprintf(stdout, "verifying output integrity\n");
    if (!verify_data_integrity(strings, root, append_byte)) {
        fprintf(stderr, "huffpuff: encoded data failed verification\n");
        /* Cleanup */
        huffman_delete_node(root);
        destroy_string_list(strings);
        return(-1);
    }

    int result = EXIT_FAILURE;
    table_output = fopen(table_output_filename, "w");
    if (!table_output) {
        fprintf(stderr, "huffpuff: failed to open '%s' for writing\n", table_output_filename);
        goto cleanup;
    }
    if (same_file(table_output_filename, data_output_filename)) {
        fprintf(stderr, "huffpuff: outputs must be distinct\n");
        fclose(table_output);
        goto cleanup;
    }
    data_output = fopen(data_output_filename, "w");
    if (!data_output) {
        fprintf(stderr, "huffpuff: failed to open '%s' for writing\n", data_output_filename);
        fclose(table_output);
        goto cleanup;
    }
    fprintf(data_output, "; Huffman-encoded string data automatically generated by huffpuff.\n");

    /* Print the Huffman codes in code length order. */
    if (verbose)
        fprintf(stdout, "writing Huffman decoder table\n");
    fprintf(table_output, "; Huffman decoder table automatically generated by huffpuff.\n");
    if (table_label && strlen(table_label))
        fprintf(table_output, "%s:\n", table_label);
    write_huffman_codes(table_output, root, charmap, node_label_prefix);

    int table_ok = close_output(table_output);

    if (generate_string_table) {
        /* Print string pointer table */
        size_t i;
        string_list_t *lst;
        if (verbose)
            fprintf(stdout, "writing string pointer table\n");
        if (string_table_label && strlen(string_table_label))
            fprintf(data_output, "%s:\n", string_table_label);
        for (i = 0, lst = strings; lst != 0; lst = lst->next, ++i) {
            fprintf(data_output, ".dw %sString%zu\n",
                    string_label_prefix, i);
        }
    }

    /* Write the Huffman-encoded strings. */
    if (verbose)
        fprintf(stdout, "writing encoded string data\n");
    write_huffman_strings(data_output, strings, string_label_prefix);

    if (!close_output(data_output) || !table_ok) {
        fprintf(stderr, "huffpuff: failed to write output\n");
        goto cleanup;
    }
    if (verbose) {
        if (char_count) {
            double percent = (double)encoded_size * 100.0 / (double)char_count;
            fprintf(stdout, "compressed size: %u%%\n", (unsigned int)percent);
        } else {
            fprintf(stdout, "compressed size: 0 B (empty input)\n");
        }
    }
    result = EXIT_SUCCESS;

cleanup:
    huffman_delete_node(root);
    destroy_string_list(strings);
    return result;
}
