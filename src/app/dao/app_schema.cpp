#include "app_schema.h"

#include "social_dao.h"
#include "todo_dao.h"
#include "user_dao.h"

namespace APP_NAMESPACE {

SchemaSnapshot app_schema() {
    return {UserDao::describe_table(),          SocialPostDao::describe_table(),
            SocialCommentDao::describe_table(), SocialLikeDao::describe_table(),
            TodoListDao::describe_table(),      TodoItemDao::describe_table()};
}

}
