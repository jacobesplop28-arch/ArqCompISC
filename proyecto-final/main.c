#define F_CPU 16000000UL
#include <avr/io.h>
#include <avr/interrupt.h>
#include <avr/pgmspace.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#define RX_SZ    64
#define LINE_MAX 80
#define STK_MAX  32
#define HIST_MAX 4
#define BAUD     9600UL
#define UBRR_VAL (((F_CPU + 8UL * BAUD) / (16UL * BAUD)) - 1UL)
#define OP_NEG   'u'
#define PUTS(s) uart_puts_P(PSTR(s))

typedef enum { E_OK, ERR_DIV0, ERR_PAREN, ERR_CHAR, ERR_OVF, ERR_SYN, ERR_NUM } err_t;

static volatile char    rx_buf[RX_SZ];
static volatile uint8_t rx_h = 0, rx_t = 0;

static char    hist[HIST_MAX][LINE_MAX + 1];
static uint8_t h_cnt = 0, h_idx = 0;

static void uart_init(void) {
    UBRR0H = (uint8_t)(UBRR_VAL >> 8);
    UBRR0L = (uint8_t)(UBRR_VAL & 0xFF);
    UCSR0A = 0;
    UCSR0B = (1 << RXEN0) | (1 << TXEN0) | (1 << RXCIE0);
    UCSR0C = (1 << UCSZ01) | (1 << UCSZ00);
}

static void uart_tx(char c) {
    while (!(UCSR0A & (1 << UDRE0)));
    UDR0 = c;
}

static void uart_puts(const char *s) {
    while (*s) uart_tx(*s++);
}

static void uart_puts_P(const char *p) {
    char c;
    while ((c = (char)pgm_read_byte(p++))) uart_tx(c);
}

static void uart_puti(int32_t n) {
    char b[12];
    ltoa(n, b, 10);
    uart_puts(b);
}

static void uart_putu(uint16_t n) {
    char b[6];
    utoa(n, b, 10);
    uart_puts(b);
}

ISR(USART_RX_vect) {
    char c = UDR0;
    uint8_t nxt = (rx_h + 1) & (RX_SZ - 1);
    if (nxt != rx_t) {
        rx_buf[rx_h] = c;
        rx_h = nxt;
    }
}

static uint8_t uart_avail(void) { return rx_h != rx_t; }

static char uart_rx(void) {
    char c = rx_buf[rx_t];
    rx_t = (rx_t + 1) & (RX_SZ - 1);
    return c;
}

static void t1_init(void) {
    TCCR1A = 0;
    TCCR1B = 0;
}

static int8_t prec(char op) {
    if (op == OP_NEG) return 3;
    if (op == '*' || op == '/') return 2;
    if (op == '+' || op == '-') return 1;
    return 0;
}

static err_t apply_op(int32_t *vs, int8_t *vp, char op) {
    if (op == OP_NEG) {
        if (*vp < 0) return ERR_SYN;
        if (vs[*vp] == INT32_MIN) return ERR_NUM;
        vs[*vp] = -vs[*vp];
        return E_OK;
    }

    if (*vp < 1) return ERR_SYN;
    int32_t b = vs[(*vp)--];
    int32_t a = vs[(*vp)--];
    int32_t r = 0;

    if (op == '+')      { if (__builtin_add_overflow(a, b, &r)) return ERR_NUM; }
    else if (op == '-') { if (__builtin_sub_overflow(a, b, &r)) return ERR_NUM; }
    else if (op == '*') { if (__builtin_mul_overflow(a, b, &r)) return ERR_NUM; }
    else if (op == '/') {
        if (b == 0) return ERR_DIV0;
        if (a == INT32_MIN && b == -1) return ERR_NUM;
        r = a / b;
    }
    vs[++(*vp)] = r;
    return E_OK;
}

static err_t eval_expr(const char *s, int32_t *res) {
    int32_t vs[STK_MAX];
    char    os[STK_MAX];
    int8_t  vp = -1, op = -1;
    uint8_t i = 0, exp_n = 1;

    while (s[i]) {
        char c = s[i];

        if (c == ' ' || c == '\t') { i++; continue; }

        if (c >= '0' && c <= '9') {
            if (!exp_n) return ERR_SYN;
            int32_t n = 0;
            while (s[i] >= '0' && s[i] <= '9') {
                uint8_t d = (uint8_t)(s[i] - '0');
                if (n > (INT32_MAX - d) / 10) return ERR_NUM;
                n = n * 10 + d;
                i++;
            }
            if (vp >= STK_MAX - 1) return ERR_OVF;
            vs[++vp] = n;
            exp_n = 0;
        } else if (c == '(') {
            if (!exp_n) return ERR_SYN;
            if (op >= STK_MAX - 1) return ERR_OVF;
            os[++op] = c;
            i++;
        } else if (c == ')') {
            if (exp_n) return ERR_SYN;
            while (op >= 0 && os[op] != '(') {
                err_t e = apply_op(vs, &vp, os[op--]);
                if (e != E_OK) return e;
            }
            if (op < 0) return ERR_PAREN;
            op--;
            exp_n = 0;
            i++;
        } else if (c == '-' && exp_n) {
            if (op >= STK_MAX - 1) return ERR_OVF;
            os[++op] = OP_NEG;
            i++;
        } else if (c == '+' || c == '-' || c == '*' || c == '/') {
            if (exp_n) return ERR_SYN;
            while (op >= 0 && os[op] != '(' && prec(os[op]) >= prec(c)) {
                err_t e = apply_op(vs, &vp, os[op--]);
                if (e != E_OK) return e;
            }
            if (op >= STK_MAX - 1) return ERR_OVF;
            os[++op] = c;
            exp_n = 1;
            i++;
        } else {
            return ERR_CHAR;
        }
    }

    if (exp_n) return ERR_SYN;

    while (op >= 0) {
        if (os[op] == '(') return ERR_PAREN;
        err_t e = apply_op(vs, &vp, os[op--]);
        if (e != E_OK) return e;
    }

    if (vp != 0) return ERR_SYN;
    *res = vs[0];
    return E_OK;
}

static void hist_add(const char *ln) {
    if (h_cnt && strcmp(hist[h_cnt - 1], ln) == 0) {
        h_idx = h_cnt;
        return;
    }
    if (h_cnt < HIST_MAX) {
        strcpy(hist[h_cnt++], ln);
    } else {
        for (uint8_t i = 1; i < HIST_MAX; i++) strcpy(hist[i - 1], hist[i]);
        strcpy(hist[HIST_MAX - 1], ln);
    }
    h_idx = h_cnt;
}

static void clr_ui(uint8_t len) {
    while (len--) PUTS("\b \b");
}

static uint8_t recall(char *ln, uint8_t old_len) {
    clr_ui(old_len);
    if (h_idx < h_cnt) {
        strcpy(ln, hist[h_idx]);
        uart_puts(ln);
        return (uint8_t)strlen(ln);
    }
    ln[0] = '\0';
    return 0;
}

static void trim(char *s) {
    uint8_t n = (uint8_t)strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = '\0';
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

static void exec_cmd(char *ln) {
    if (strcasecmp_P(ln, PSTR("help")) == 0) {
        PUTS("Comandos:\r\n"
             "  help  - Muestra esta ayuda\r\n"
             "  clear - Limpia la pantalla\r\n"
             "Uso: Escribe expresiones infijas (ej. (2+3)*4) con enteros de 32-bit.\r\n"
             "Ops: +, -, *, /, ( ) y menos unario | Flechas arriba/abajo: historial.\r\n"
             "Nota: La division por cero, parentesis sin cerrar o sintaxis invalida marcan error.\r\n");
        return;
    }
    if (strcasecmp_P(ln, PSTR("clear")) == 0) {
        PUTS("\033[2J\033[H");
        return;
    }

    int32_t res = 0;
    TIFR1  = (1 << TOV1);
    TCNT1  = 0;
    TCCR1B = (1 << CS11);

    err_t err = eval_expr(ln, &res);

    TCCR1B = 0;
    uint16_t tks = TCNT1;
    uint8_t  ovf = (TIFR1 & (1 << TOV1)) ? 1 : 0;

    switch (err) {
        case E_OK:
            PUTS("= ");
            uart_puti(res);
            PUTS(" [");
            if (ovf) { PUTS(">32767"); } else { uart_putu(tks >> 1); }
            PUTS(" us]\r\n");
            break;
        case ERR_DIV0:  PUTS("Error: Division por cero\r\n");               break;
        case ERR_PAREN: PUTS("Error: Parentesis desbalanceados\r\n");       break;
        case ERR_CHAR:  PUTS("Error: Caracter invalido\r\n");               break;
        case ERR_OVF:   PUTS("Error: Desbordamiento de pila\r\n");          break;
        case ERR_SYN:   PUTS("Error: Sintaxis invalida\r\n");               break;
        case ERR_NUM:   PUTS("Error: Desbordamiento numerico (32 bits)\r\n"); break;
    }
}

int main(void) {
    char    ln[LINE_MAX + 1];
    uint8_t len = 0, esc = 0, skp = 0, cr = 0;

    uart_init();
    t1_init();
    sei();

    PUTS("\r\nATmega328P Shell (max 80 chars). Escribe 'help'.\r\n> ");

    for (;;) {
        if (!uart_avail()) continue;
        char c = uart_rx();

        if (esc) {
            cr = 0;
            if (esc == 1) {
                esc = (c == '[') ? 2 : 0;
            } else if (esc == 2) {
                if (c == 'A') {
                    if (!skp && h_idx > 0) { h_idx--; len = recall(ln, len); }
                    esc = 0;
                } else if (c == 'B') {
                    if (!skp && h_idx < h_cnt) { h_idx++; len = recall(ln, len); }
                    esc = 0;
                } else if (c >= '0' && c <= '9') {
                    esc = 3;
                } else {
                    esc = 0;
                }
            } else {
                if (c == '~' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) esc = 0;
            }
            continue;
        }
        if (c == '\033') { cr = 0; esc = 1; continue; }

        if (c == '\r' || c == '\n') {
            if (c == '\n' && cr) { cr = 0; continue; }
            cr = (c == '\r');

            if (skp) { skp = 0; PUTS("\r\n> "); continue; }
            PUTS("\r\n");
            ln[len] = '\0';
            trim(ln);
            if (ln[0]) {
                hist_add(ln);
                exec_cmd(ln);
            }
            len = 0;
            h_idx = h_cnt;
            PUTS("> ");
            continue;
        }

        cr = 0;
        if (skp) continue;

        if (c == '\b' || c == 127) {
            if (len > 0) { len--; PUTS("\b \b"); }
        } else if (c >= 32 && c <= 126) {
            if (len < LINE_MAX) {
                ln[len++] = c;
                uart_tx(c);
            } else {
                PUTS("\r\nError: Longitud maxima (80) excedida");
                skp = 1;
                len = 0;
            }
        }
    }
}