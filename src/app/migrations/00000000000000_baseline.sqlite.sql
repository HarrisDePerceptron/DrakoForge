CREATE TABLE "users" ("username" TEXT NOT NULL UNIQUE, "password_hash" TEXT NOT NULL, "seed_key" TEXT UNIQUE, "roles" TEXT NOT NULL DEFAULT '["member"]', "id" INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, "deleted_at" DATETIME, "created_at" DATETIME, "updated_at" DATETIME);

CREATE INDEX "idx_5_users_created_at" ON "users" ("created_at" DESC);

CREATE INDEX "idx_5_users_updated_at" ON "users" ("updated_at" DESC);

CREATE TRIGGER "app_ts_users_insert" AFTER INSERT ON "users" BEGIN UPDATE "users" SET created_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now'), updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;

CREATE TRIGGER "app_ts_users_update" AFTER UPDATE OF "username", "password_hash", "seed_key", "roles", "id", "deleted_at" ON "users" BEGIN UPDATE "users" SET updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;

CREATE TABLE "social_posts" ("author_id" INTEGER NOT NULL REFERENCES "users" ("id") ON UPDATE RESTRICT ON DELETE RESTRICT, "text" TEXT NOT NULL, "id" INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, "deleted_at" DATETIME, "created_at" DATETIME, "updated_at" DATETIME);

CREATE INDEX "idx_12_social_posts_created_at" ON "social_posts" ("created_at" DESC);

CREATE INDEX "idx_12_social_posts_updated_at" ON "social_posts" ("updated_at" DESC);

CREATE TRIGGER "app_ts_social_posts_insert" AFTER INSERT ON "social_posts" BEGIN UPDATE "social_posts" SET created_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now'), updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;

CREATE TRIGGER "app_ts_social_posts_update" AFTER UPDATE OF "author_id", "text", "id", "deleted_at" ON "social_posts" BEGIN UPDATE "social_posts" SET updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;

CREATE TABLE "social_comments" ("post_id" INTEGER NOT NULL REFERENCES "social_posts" ("id") ON UPDATE RESTRICT ON DELETE RESTRICT, "author_id" INTEGER NOT NULL REFERENCES "users" ("id") ON UPDATE RESTRICT ON DELETE RESTRICT, "text" TEXT NOT NULL, "id" INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, "deleted_at" DATETIME, "created_at" DATETIME, "updated_at" DATETIME);

CREATE INDEX "idx_15_social_comments_post_id" ON "social_comments" ("post_id");

CREATE INDEX "idx_15_social_comments_created_at" ON "social_comments" ("created_at" DESC);

CREATE INDEX "idx_15_social_comments_updated_at" ON "social_comments" ("updated_at" DESC);

CREATE TRIGGER "app_ts_social_comments_insert" AFTER INSERT ON "social_comments" BEGIN UPDATE "social_comments" SET created_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now'), updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;

CREATE TRIGGER "app_ts_social_comments_update" AFTER UPDATE OF "post_id", "author_id", "text", "id", "deleted_at" ON "social_comments" BEGIN UPDATE "social_comments" SET updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;

CREATE TABLE "social_likes" ("post_id" INTEGER NOT NULL REFERENCES "social_posts" ("id") ON UPDATE RESTRICT ON DELETE RESTRICT, "user_id" INTEGER NOT NULL REFERENCES "users" ("id") ON UPDATE RESTRICT ON DELETE RESTRICT, "id" INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, "deleted_at" DATETIME, "created_at" DATETIME, "updated_at" DATETIME);

CREATE INDEX "idx_12_social_likes_created_at" ON "social_likes" ("created_at" DESC);

CREATE INDEX "idx_12_social_likes_updated_at" ON "social_likes" ("updated_at" DESC);

CREATE UNIQUE INDEX "uq_12_social_likes_7_post_id_7_user_id" ON "social_likes" ("post_id", "user_id");

CREATE TRIGGER "app_ts_social_likes_insert" AFTER INSERT ON "social_likes" BEGIN UPDATE "social_likes" SET created_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now'), updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;

CREATE TRIGGER "app_ts_social_likes_update" AFTER UPDATE OF "post_id", "user_id", "id", "deleted_at" ON "social_likes" BEGIN UPDATE "social_likes" SET updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;

CREATE TABLE "todo_lists" ("owner_id" INTEGER NOT NULL REFERENCES "users" ("id") ON UPDATE RESTRICT ON DELETE RESTRICT, "title" TEXT NOT NULL, "new_field" TEXT, "id" INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, "deleted_at" DATETIME, "created_at" DATETIME, "updated_at" DATETIME);

CREATE INDEX "idx_10_todo_lists_owner_id" ON "todo_lists" ("owner_id");

CREATE INDEX "idx_10_todo_lists_created_at" ON "todo_lists" ("created_at" DESC);

CREATE INDEX "idx_10_todo_lists_updated_at" ON "todo_lists" ("updated_at" DESC);

CREATE TRIGGER "app_ts_todo_lists_insert" AFTER INSERT ON "todo_lists" BEGIN UPDATE "todo_lists" SET created_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now'), updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;

CREATE TRIGGER "app_ts_todo_lists_update" AFTER UPDATE OF "owner_id", "title", "new_field", "id", "deleted_at" ON "todo_lists" BEGIN UPDATE "todo_lists" SET updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;

CREATE TABLE "todo_items" ("list_id" INTEGER NOT NULL REFERENCES "todo_lists" ("id") ON UPDATE RESTRICT ON DELETE RESTRICT, "title" TEXT NOT NULL, "done" INTEGER NOT NULL DEFAULT 0 CHECK ("done" IS NULL OR (typeof("done") = 'integer' AND "done" IN (0, 1))), "id" INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, "deleted_at" DATETIME, "created_at" DATETIME, "updated_at" DATETIME);

CREATE INDEX "idx_10_todo_items_list_id" ON "todo_items" ("list_id");

CREATE INDEX "idx_10_todo_items_created_at" ON "todo_items" ("created_at" DESC);

CREATE INDEX "idx_10_todo_items_updated_at" ON "todo_items" ("updated_at" DESC);

CREATE TRIGGER "app_ts_todo_items_insert" AFTER INSERT ON "todo_items" BEGIN UPDATE "todo_items" SET created_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now'), updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;

CREATE TRIGGER "app_ts_todo_items_update" AFTER UPDATE OF "list_id", "title", "done", "id", "deleted_at" ON "todo_items" BEGIN UPDATE "todo_items" SET updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;

