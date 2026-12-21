/* Agent7XP — вшитый набор корневых сертификатов.
 *
 * Все сертификаты лежат в одном DER-буфере a7_ca_bundle[], а таблица
 * a7_ca_certs[] задаёт границы каждого из них: mbedtls_x509_crt_parse_der()
 * принимает ровно один DER-сертификат за вызов. */
#ifndef A7_CA_BUNDLE_H
#define A7_CA_BUNDLE_H

typedef struct {
    unsigned int off;   /* смещение от начала a7_ca_bundle */
    unsigned int len;   /* длина DER-сертификата */
} A7CaCert;

extern const unsigned char a7_ca_bundle[];
extern const unsigned int  a7_ca_bundle_len;
extern const A7CaCert     a7_ca_certs[];
extern const unsigned int a7_ca_cert_count;

#endif /* A7_CA_BUNDLE_H */
