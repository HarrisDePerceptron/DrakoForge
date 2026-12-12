#include "dao_datetime.h"

#include <format>

namespace APP_NAMESPACE::detail {

DaoDateTime read_dao_date_time(std::string text) {
    if (text.size() < 22 || text[10] != ' ')
        return parse_dao_date_time(text);
    const auto zone = text.find_first_of("+-", 19);
    if (zone == std::string::npos || zone > 23 ||
        (zone > 19 && (text[19] != '.' || zone == 20)))
        throw std::runtime_error("invalid timestamp");
    const auto offset = text.substr(zone);
    auto digits = [&](size_t pos) {
        if (pos + 2 > offset.size() ||
            offset.find_first_not_of("0123456789", pos) < pos + 2)
            throw std::runtime_error("invalid UTC offset");
        return (offset[pos] - '0') * 10 + offset[pos + 1] - '0';
    };
    if (offset.size() != 3 && (offset.size() != 6 || offset[3] != ':'))
        throw std::runtime_error("invalid UTC offset");
    const auto hours = digits(1), minutes = offset.size() == 6 ? digits(4) : 0;
    if (hours > 15 || minutes >= 60)
        throw std::runtime_error("invalid UTC offset");
    text.resize(zone);
    text[10] = 'T';
    if (zone == 19)
        text += '.';
    text.resize(23, '0');
    return parse_dao_date_time(text + "Z") -
           std::chrono::minutes((offset[0] == '-' ? -1 : 1) *
                                (hours * 60 + minutes));
}

std::string format_dao_date_time(DaoDateTime value) {
    using namespace std::chrono;
    if (value < sys_days{year{0} / January / 1} ||
        value >= sys_days{year{10000} / January / 1}) {
        throw std::out_of_range("DAO UTC datetime must have a four-digit year");
    }
    return std::format("{:%FT%T}Z", value);
}

}
