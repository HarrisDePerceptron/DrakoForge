#pragma once

#include "social_dao.h"
#include "todo_dao.h"
#include "user_dao.h"

namespace APP_NAMESPACE {

struct Daos {
    UserDao users;
    SocialPostDao posts;
    SocialCommentDao comments;
    SocialLikeDao likes;
    TodoListDao lists;
    TodoItemDao items;
};

}
