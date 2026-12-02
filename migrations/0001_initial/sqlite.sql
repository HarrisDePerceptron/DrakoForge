CREATE TABLE "users" ("created_at" TEXT, "deleted_at" TEXT, "id" INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, "password_hash" TEXT NOT NULL, "roles" TEXT NOT NULL DEFAULT '["member"]', "seed_key" TEXT UNIQUE, "updated_at" TEXT, "username" TEXT NOT NULL UNIQUE);
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_5_users_created_at" ON "users" ("created_at" DESC);
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_5_users_updated_at" ON "users" ("updated_at" DESC);
-- drakoforge:statement
CREATE TRIGGER "app_ts_users_insert" AFTER INSERT ON "users" BEGIN UPDATE "users" SET created_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now'), updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;
-- drakoforge:statement
CREATE TRIGGER "app_ts_users_update" AFTER UPDATE OF "deleted_at", "id", "password_hash", "roles", "seed_key", "username" ON "users" BEGIN UPDATE "users" SET updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;
-- drakoforge:statement
CREATE TABLE "social_posts" ("author_id" INTEGER NOT NULL REFERENCES "users" ("id") ON UPDATE RESTRICT ON DELETE RESTRICT, "created_at" TEXT, "deleted_at" TEXT, "id" INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, "text" TEXT NOT NULL, "updated_at" TEXT);
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_12_social_posts_created_at" ON "social_posts" ("created_at" DESC);
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_12_social_posts_updated_at" ON "social_posts" ("updated_at" DESC);
-- drakoforge:statement
CREATE TRIGGER "app_ts_social_posts_insert" AFTER INSERT ON "social_posts" BEGIN UPDATE "social_posts" SET created_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now'), updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;
-- drakoforge:statement
CREATE TRIGGER "app_ts_social_posts_update" AFTER UPDATE OF "author_id", "deleted_at", "id", "text" ON "social_posts" BEGIN UPDATE "social_posts" SET updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;
-- drakoforge:statement
CREATE TABLE "social_comments" ("author_id" INTEGER NOT NULL REFERENCES "users" ("id") ON UPDATE RESTRICT ON DELETE RESTRICT, "created_at" TEXT, "deleted_at" TEXT, "id" INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, "post_id" INTEGER NOT NULL REFERENCES "social_posts" ("id") ON UPDATE RESTRICT ON DELETE RESTRICT, "text" TEXT NOT NULL, "updated_at" TEXT);
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_15_social_comments_created_at" ON "social_comments" ("created_at" DESC);
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_15_social_comments_post_id" ON "social_comments" ("post_id");
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_15_social_comments_updated_at" ON "social_comments" ("updated_at" DESC);
-- drakoforge:statement
CREATE TRIGGER "app_ts_social_comments_insert" AFTER INSERT ON "social_comments" BEGIN UPDATE "social_comments" SET created_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now'), updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;
-- drakoforge:statement
CREATE TRIGGER "app_ts_social_comments_update" AFTER UPDATE OF "author_id", "deleted_at", "id", "post_id", "text" ON "social_comments" BEGIN UPDATE "social_comments" SET updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;
-- drakoforge:statement
CREATE TABLE "social_likes" ("created_at" TEXT, "deleted_at" TEXT, "id" INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, "post_id" INTEGER NOT NULL REFERENCES "social_posts" ("id") ON UPDATE RESTRICT ON DELETE RESTRICT, "updated_at" TEXT, "user_id" INTEGER NOT NULL REFERENCES "users" ("id") ON UPDATE RESTRICT ON DELETE RESTRICT);
-- drakoforge:statement
CREATE UNIQUE INDEX "uq_12_social_likes_7_post_id_7_user_id" ON "social_likes" ("post_id", "user_id");
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_12_social_likes_created_at" ON "social_likes" ("created_at" DESC);
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_12_social_likes_updated_at" ON "social_likes" ("updated_at" DESC);
-- drakoforge:statement
CREATE TRIGGER "app_ts_social_likes_insert" AFTER INSERT ON "social_likes" BEGIN UPDATE "social_likes" SET created_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now'), updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;
-- drakoforge:statement
CREATE TRIGGER "app_ts_social_likes_update" AFTER UPDATE OF "deleted_at", "id", "post_id", "user_id" ON "social_likes" BEGIN UPDATE "social_likes" SET updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;
-- drakoforge:statement
CREATE TABLE "todo_lists" ("created_at" TEXT, "deleted_at" TEXT, "id" INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, "owner_id" INTEGER NOT NULL REFERENCES "users" ("id") ON UPDATE RESTRICT ON DELETE RESTRICT, "title" TEXT NOT NULL, "updated_at" TEXT);
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_10_todo_lists_created_at" ON "todo_lists" ("created_at" DESC);
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_10_todo_lists_owner_id" ON "todo_lists" ("owner_id");
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_10_todo_lists_updated_at" ON "todo_lists" ("updated_at" DESC);
-- drakoforge:statement
CREATE TRIGGER "app_ts_todo_lists_insert" AFTER INSERT ON "todo_lists" BEGIN UPDATE "todo_lists" SET created_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now'), updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;
-- drakoforge:statement
CREATE TRIGGER "app_ts_todo_lists_update" AFTER UPDATE OF "deleted_at", "id", "owner_id", "title" ON "todo_lists" BEGIN UPDATE "todo_lists" SET updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;
-- drakoforge:statement
CREATE TABLE "todo_items" ("created_at" TEXT, "deleted_at" TEXT, "done" INTEGER NOT NULL DEFAULT 0, "id" INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, "list_id" INTEGER NOT NULL REFERENCES "todo_lists" ("id") ON UPDATE RESTRICT ON DELETE RESTRICT, "title" TEXT NOT NULL, "updated_at" TEXT);
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_10_todo_items_created_at" ON "todo_items" ("created_at" DESC);
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_10_todo_items_list_id" ON "todo_items" ("list_id");
-- drakoforge:statement
CREATE INDEX IF NOT EXISTS "idx_10_todo_items_updated_at" ON "todo_items" ("updated_at" DESC);
-- drakoforge:statement
CREATE TRIGGER "app_ts_todo_items_insert" AFTER INSERT ON "todo_items" BEGIN UPDATE "todo_items" SET created_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now'), updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;
-- drakoforge:statement
CREATE TRIGGER "app_ts_todo_items_update" AFTER UPDATE OF "deleted_at", "done", "id", "list_id", "title" ON "todo_items" BEGIN UPDATE "todo_items" SET updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now') WHERE "id" = NEW."id"; END;
