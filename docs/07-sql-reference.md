# SQL reference

A small dialect over the one key-value space nDB has. Use it at the `./bin/ndb -c` prompt or [over the network](03-api-reference.md#query).

| Statement | What it does |
|-----------|--------------|
| `INSERT INTO kv (key, value) VALUES ('k', 'v')` | Store a value, replacing the old one if the key exists |
| `PUT 'k' 'v'` | The same, shorter |
| `SELECT * FROM kv` | List keys and values in key order |
| `GET 'k'` | One value |
| `DELETE FROM kv WHERE key = 'k'` | Delete one key |
| `DELETE 'k'` | The same, shorter |
| `COMPACT` | Merge the files on disk now |
| `STATS` | [Six numbers about the engine](05-operations.md#checking-on-it) |

Keywords work in any case, and a `;` at the end is optional.

There are no tables. A statement needs a table name because SQL does, but every name means the same key space, so `kv` is only a habit.

## SELECT

```sql
SELECT * FROM kv WHERE key >= 'user:' ORDER BY key LIMIT 100 OFFSET 200
```

- `WHERE` takes one condition on `key`, with `=`, `!=`, `<>`, `<`, `<=`, `>` or `>=` and a quoted value. Keys are compared byte by byte.
- Rows always come back in key order, so `ORDER BY key` is allowed but changes nothing.
- Without a `LIMIT` you get at most 1,000 rows.
- Every row has the key and the value, whatever columns you name.

To list everything under a prefix, use the prefix as the lower end and stop at the first key that doesn't match:

```sql
SELECT * FROM kv WHERE key >= 'user:' LIMIT 100
```

## Strings

Use single or double quotes, and the other kind inside: `'{"name":"Asha"}'`. A key made of letters, digits and underscores needs no quotes in `PUT`, `GET` and `DELETE`.

## What it doesn't have

`LIKE`, `AND`, `OR`, descending order, conditions on the value, `UPDATE`, `CREATE TABLE`, joins, transactions and functions like `COUNT`. Using one is an error. Nothing is skipped silently.
