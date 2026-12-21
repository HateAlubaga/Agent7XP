/* Agent7XP — встроенный API-ключ.
 *
 * ВНИМАНИЕ: это обфускация, а не криптозащита. Ключ, вшитый в EXE, всегда
 * можно извлечь реверс-инжинирингом. Встроенный ключ предназначен только для
 * того, чтобы приложение «просто заработало» из коробки; для серьёзного
 * использования задайте свой ключ в настройках (он хранится в зашифрованном
 * хранилище) или соберите EXE без встроенного ключа.
 *
 * Схема кодирования (см. tools/gen_builtin_key.py):
 *   h        = SHA-256(A7_BUILTIN_KEY_SEED)
 *   block_i  = SHA-256(h || uint32_le(i))
 *   blob[i]  = plain[i] XOR block_i[i % 32]
 * Декодирование — в src/cfg.c (a7_builtin_key_decode).
 */
#ifndef A7_BUILTIN_KEY_H
#define A7_BUILTIN_KEY_H

#define A7_BUILTIN_KEY_SEED "Agent7XP/builtin-key/v1"

/* Обфусцированный блоб (может быть пустым — тогда встроенного ключа нет). */
extern const unsigned char a7_builtin_key_blob[];
extern const unsigned int  a7_builtin_key_blob_len;

/* Провайдер и URL, для которых предназначен встроенный ключ. */
extern const char a7_builtin_key_provider[];
extern const char a7_builtin_key_url[];

#endif /* A7_BUILTIN_KEY_H */
