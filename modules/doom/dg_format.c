#include "dg_format.h"

static int dg_is_flag(char c)
{
    return c == '-' || c == '+' || c == ' ' || c == '#' || c == '0';
}

static int dg_is_length(char c)
{
    return c == 'h' || c == 'l' || c == 'j' || c == 'z' || c == 't' || c == 'L';
}

static int dg_is_int_conv(char c)
{
    return c == 'd' || c == 'i' || c == 'u' || c == 'x' || c == 'X' || c == 'o';
}

static int dg_put(char *dst, int o, int dstlen, char c)
{
    if (o < dstlen - 1)
        dst[o++] = c;
    return o;
}

static int dg_put_uint(char *dst, int o, int dstlen, int v)
{
    char tmp[12];
    int n = 0;

    if (v == 0)
        return dg_put(dst, o, dstlen, '0');

    while (v > 0 && n < (int)sizeof(tmp))
    {
        tmp[n++] = (char)('0' + (v % 10));
        v /= 10;
    }

    while (n > 0)
        o = dg_put(dst, o, dstlen, tmp[--n]);

    return o;
}

int dg_fix_format(const char *src, char *dst, int dstlen)
{
    int o = 0;

    if (!src || !dst || dstlen < 2)
        return -1;

    while (*src)
    {
        if (*src != '%')
        {
            o = dg_put(dst, o, dstlen, *src++);
            continue;
        }

        if (src[1] == '%')
        {
            o = dg_put(dst, o, dstlen, '%');
            o = dg_put(dst, o, dstlen, '%');
            src += 2;
            continue;
        }

        const char *p = src + 1;
        char flags[8];
        int nf = 0;
        int has_zero = 0;

        while (*p && dg_is_flag(*p))
        {
            if (nf < (int)sizeof(flags)) flags[nf++] = *p;
            if (*p == '0') has_zero = 1;
            p++;
        }

        char width[16];
        int nw = 0;
        int w = 0;
        int star_width = 0;

        while (*p >= '0' && *p <= '9')
        {
            if (nw < (int)sizeof(width)) width[nw++] = *p;
            w = w * 10 + (*p - '0');
            p++;
        }

        if (*p == '*')
        {
            star_width = 1;
            p++;
        }

        int prec = -1;
        int star_prec = 0;

        if (*p == '.')
        {
            p++;
            if (*p == '*')
            {
                star_prec = 1;
                p++;
            }
            else
            {
                prec = 0;
                while (*p >= '0' && *p <= '9')
                {
                    prec = prec * 10 + (*p - '0');
                    p++;
                }
            }
        }

        while (*p && dg_is_length(*p))
            p++;

        char conv = *p;
        if (!conv)
        {
            o = dg_put(dst, o, dstlen, '%');
            break;
        }

        int is_int = dg_is_int_conv(conv);
        int zero = has_zero;

        if (prec >= 0 && is_int && !star_prec)
        {
            zero = 1;
            if (prec > w) w = prec;
            prec = -1;
        }

        o = dg_put(dst, o, dstlen, '%');

        for (int i = 0; i < nf; i++)
            if (flags[i] != '0')
                o = dg_put(dst, o, dstlen, flags[i]);

        if (zero)
            o = dg_put(dst, o, dstlen, '0');

        if (star_width)
        {
            o = dg_put(dst, o, dstlen, '*');
        }
        else if (nw || w)
        {
            o = dg_put_uint(dst, o, dstlen, w);
        }

        if (prec >= 0 && !star_prec)
        {
            o = dg_put(dst, o, dstlen, '.');
            o = dg_put_uint(dst, o, dstlen, prec);
        }
        else if (star_prec)
        {
            o = dg_put(dst, o, dstlen, '.');
            o = dg_put(dst, o, dstlen, '*');
        }

        if (conv == 'i' || conv == 'u')
            conv = 'd';
        else if (conv == 'p')
            conv = 'x';

        o = dg_put(dst, o, dstlen, conv);
        src = p + 1;
    }

    dst[o] = 0;
    return o;
}
