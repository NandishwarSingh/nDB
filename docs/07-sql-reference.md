# SQL Reference

Ndb-C supports a subset of SQL for familiar key-value operations.

---

## Supported Statements

| Statement | Syntax | Description |
|-----------|--------|-------------|
| INSERT | `INSERT INTO kv ...` | Store key-value |
| SELECT | `SELECT * FROM kv ...` | Retrieve data |
| DELETE | `DELETE FROM kv ...` | Remove key |
| PUT | `PUT 'key' 'value'` | Store (shorthand) |
| GET | `GET 'key'` | Retrieve (shorthand) |

---

## INSERT

```sql
INSERT INTO kv (key, value) VALUES ('user:123', '{"name":"Alice"}');
```

### Response
```json
{"affected": 1, "success": true}
```

---

## SELECT

```sql
-- Get single key
SELECT * FROM kv WHERE key = 'user:123';

-- Get all keys (be careful!)
SELECT * FROM kv;

-- With LIMIT
SELECT * FROM kv LIMIT 100;
```

### Response
```json
{
  "rows": [
    {"key": "user:123", "value": "{\"name\":\"Alice\"}"}
  ],
  "count": 1
}
```

---

## DELETE

```sql
DELETE FROM kv WHERE key = 'user:123';
```

### Response
```json
{"affected": 1, "success": true}
```

---

## PUT/GET Shorthand

Simpler syntax for key-value operations:

```sql
-- Store
PUT 'hello' 'world'

-- Retrieve
GET 'hello'
```

---

## WHERE Clause

### Operators

| Operator | Example | Description |
|----------|---------|-------------|
| `=` | `key = 'foo'` | Exact match |
| `!=`, `<>` | `key != 'foo'` | Not equal |
| `LIKE` | `key LIKE 'user:%'` | Pattern match |

### LIKE Patterns

| Pattern | Matches |
|---------|---------|
| `'user:%'` | Keys starting with `user:` |
| `'%:settings'` | Keys ending with `:settings` |
| `'%123%'` | Keys containing `123` |

---

## Data Types

| Type | SQL Literal | Example |
|------|-------------|---------|
| String | `'...'` | `'hello world'` |
| Integer | `123` | `42` |
| Float | `12.34` | `3.14159` |
| NULL | `NULL` | `NULL` |

---

## Sending SQL via Protocol

Use `MSG_QUERY` (type = 1):

```javascript
const sql = "SELECT * FROM kv WHERE key = 'user:123'";

const header = Buffer.alloc(5);
header[0] = 1;  // MSG_QUERY
header.writeUInt32BE(sql.length, 1);

client.write(Buffer.concat([header, Buffer.from(sql)]));
```

---

## Limitations

| Feature | Status |
|---------|--------|
| JOINs | ❌ Not supported |
| Transactions | ❌ Not supported |
| Indexes | ❌ Single primary key only |
| ORDER BY | ⚠️ Limited support |
| Aggregations | ❌ No COUNT, SUM, etc. |

---

## Examples

### Store User Profile
```sql
INSERT INTO kv (key, value) VALUES (
  'user:123',
  '{"name":"Alice","email":"alice@example.com","age":30}'
);
```

### Retrieve User
```sql
SELECT * FROM kv WHERE key = 'user:123';
```

### Delete User
```sql
DELETE FROM kv WHERE key = 'user:123';
```

### Find All Users
```sql
SELECT * FROM kv WHERE key LIKE 'user:%' LIMIT 100;
```

---

## Next Steps

- [API Reference](03-api-reference.md) — Binary protocol
- [Internals](08-internals.md) — How queries are executed
