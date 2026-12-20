#include "db.h"

#include <stdio.h>

int main(void) {
    const char *db_path = "demo_app.db";
    Database *db = NULL;

    /* Remove any leftover demo file so repeated runs start cleanly */
    (void)remove(db_path);

    if (db_open(db_path, &db) != DB_OK) {
        fprintf(stderr, "Failed to open embedded database '%s'\n", db_path);
        return 1;
    }

    const char *setup_sql =
        "CREATE TABLE students ("
        "  id INT PRIMARY KEY,"
        "  name TEXT,"
        "  gpa FLOAT"
        ");"
        "INSERT INTO students VALUES (101, 'Ali Hassan', 3.72);"
        "INSERT INTO students VALUES (102, 'Mona Adel', 3.91);"
        "INSERT INTO students VALUES (103, 'Omar Tarek', 3.25);"
        "INSERT INTO students VALUES (104, 'Salma Nour', 3.84);";

    if (db_exec(db, setup_sql, stdout) != DB_OK) {
        (void)db_close(db);
        return 1;
    }

    printf("\n--- Honor Roll (GPA >= 3.7, sorted descending) ---\n");
    (void)db_exec(db,
        "SELECT id, name, gpa FROM students "
        "WHERE gpa >= 3.7 ORDER BY gpa DESC;",
        stdout);

    printf("\n--- Primary-Key B-Tree Lookup (id = 102) ---\n");
    (void)db_exec(db, "SELECT * FROM students WHERE id = 102;", stdout);

    printf("\n--- Engine Stats ---\n");
    (void)db_exec(db, ".stats", stdout);

    if (db_close(db) != DB_OK) {
        fprintf(stderr, "Failed to close database cleanly\n");
        return 1;
    }
    return 0;
}
