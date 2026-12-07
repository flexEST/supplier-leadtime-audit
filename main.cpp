#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace std::chrono;
using Day = sys_days;
using Qty = std::int64_t;
using Row = std::vector<std::string>;
using Key = std::pair<std::string, std::string>;

std::string trim(std::string s) {
    auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return "";
    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

class CSV {
    std::istream &in;
    size_t line = 1;
    int next() {
        int c = in.get();
        if (c == '\r' && in.peek() == '\n') { in.get(); c = '\n'; }
        if (c == '\n') ++line;
        return c;
    }
public:
    size_t start = 1;
    explicit CSV(std::istream &source) : in(source) {}
    bool read(Row &row) {
        row.clear();
        start = line;
        std::string field;
        enum { fresh, plain, quoted, closed } mode = fresh;
        bool any = false;
        while (true) {
            const int c = next();
            if (c < 0 && in.bad()) throw std::runtime_error("read failure");
            if (c < 0 && !any) return false;
            any = true;
            if (mode == quoted) {
                if (c < 0) throw std::runtime_error("unterminated quoted field");
                if (c == '"') mode = closed;
                else field.push_back(static_cast<char>(c));
            } else if (mode == closed && c == '"') {
                field.push_back('"'); mode = quoted;
            } else if (c == ',' || c == '\n' || c < 0) {
                row.push_back(trim(std::move(field)));
                field.clear();
                mode = fresh;
                if (c != ',') return true;
            } else if (mode == fresh && c == '"') {
                mode = quoted;
            } else {
                if (mode == closed || c == '"' || c == '\r') throw std::runtime_error("invalid CSV quoting");
                mode = plain;
                field.push_back(static_cast<char>(c));
            }
            if (field.size() > 65536 || row.size() > 6) throw std::runtime_error("oversized CSV record");
        }
    }
};

template<typename Handler>
void rows(std::istream &in, const std::string &name, const Row &columns, Handler handle) {
    CSV reader(in);
    Row row;
    try {
        if (in.peek() == 0xef) {
            char bom[3]{};
            in.read(bom, 3);
            if (std::string_view(bom, 3) != "\xef\xbb\xbf") throw std::runtime_error("invalid UTF-8 BOM");
        }
        if (!reader.read(row) || row.size() != columns.size()) throw std::runtime_error("header has wrong number of columns");
        std::vector<size_t> positions;
        for (const auto &col : columns) {
            auto pos = std::find(row.begin(), row.end(), col);
            if (pos == row.end()) throw std::runtime_error("header is missing " + col);
            positions.push_back(static_cast<size_t>(pos - row.begin()));
        }
        for (size_t count = 0; reader.read(row); ++count) {
            if (count == 1'000'000) throw std::runtime_error("input exceeds one million rows");
            if (row.size() != columns.size()) throw std::runtime_error("wrong number of columns");
            Row sorted;
            for (size_t i = 0; i < positions.size(); ++i) {
                auto &field = row[positions[i]];
                if (field.empty()) throw std::runtime_error("empty " + columns[i]);
                sorted.push_back(std::move(field));
            }
            handle(sorted);
        }
    } catch (const std::exception &e) {
        throw std::runtime_error(name + " line " + std::to_string(reader.start) + ": " + e.what());
    }
}

Day parse_day(std::string_view s, const char *field) {
    if (s.size() == 10 && s[4] == '-' && s[7] == '-') {
        auto part = [s](size_t i, size_t n) {
            int value = 0;
            while (n--) {
                char c = s[i++];
                if (c < '0' || c > '9') return -1;
                value = value*10 + c-'0';
            }
            return value;
        };
        int yr = part(0,4), mo = part(5,2), dy = part(8,2);
        if (yr >= 1 && mo >= 1 && dy >= 1) {
            year_month_day result{year(yr), month(static_cast<unsigned>(mo)), day(static_cast<unsigned>(dy))};
            if (result.ok()) return sys_days(result);
        }
    }
    throw std::runtime_error(std::string(field) + " must be a valid YYYY-MM-DD date");
}

std::string format(Day d) {
    year_month_day ymd(d);
    std::ostringstream s;
    s << std::setfill('0') << std::setw(4) << int(ymd.year()) << '-'
      << std::setw(2) << unsigned(ymd.month()) << '-' << std::setw(2) << unsigned(ymd.day());
    return s.str();
}

Qty parse_qty(const std::string &s) {
    Qty q = 0;
    const auto result = std::from_chars(s.data(), s.data()+s.size(), q);
    if (result.ec != std::errc{} || result.ptr != s.data()+s.size() || q <= 0)
        throw std::runtime_error("quantity must be a positive integer");
    return q;
}

struct Order {
    std::string supplier;
    Day placed, promise;
    Qty qty, logged = 0;
    std::vector<std::pair<Day, Qty>> receipts;
};

struct Line {
    Key key;
    Order order;
    Qty received = 0, by_promise = 0;
    std::optional<Day> completed;
    std::string status;
};

struct Supplier {
    size_t lines = 0, due = 0, met = 0, overdue = 0, today = 0, upcoming = 0, completed = 0;
    std::vector<days::rep> leads;
};

struct Report {
    Day asof;
    size_t future_orders = 0, future_receipts = 0;
    std::map<std::string,Supplier> suppliers;
    std::vector<Line> lines;
    explicit Report(Day cutoff) : asof(cutoff) {}
};

Report audit(std::istream &orders, std::istream &receipts, Day asof) {
    Report out(asof);
    std::map<Key,Order> order_map;
    std::set<std::string> receipt_ids;
    rows(orders,"orders",{"po_id","line_id","supplier","ordered_on","promised_on","quantity"},[&](const Row &r) {
        Order o{r[2],parse_day(r[3],"ordered_on"),parse_day(r[4],"promised_on"),parse_qty(r[5]),0,{}};
        if (o.promise < o.placed) throw std::runtime_error("promise precedes purchase order");
        if (!order_map.emplace(Key(r[0],r[1]),std::move(o)).second) throw std::runtime_error("duplicate purchase order line");
    });
    rows(receipts,"receipts",{"receipt_id","po_id","line_id","received_on","quantity"},[&](const Row &r) {
        if (!receipt_ids.insert(r[0]).second) throw std::runtime_error("duplicate receipt_id");
        auto it = order_map.find({r[1],r[2]});
        if (it == order_map.end()) throw std::runtime_error("receipt references unknown purchase order line");
        auto &o = it->second;
        auto d = parse_day(r[3],"received_on");
        auto q = parse_qty(r[4]);
        if (d < o.placed) throw std::runtime_error("receipt precedes purchase order");
        if (q > o.qty - o.logged) throw std::runtime_error("cumulative receipts exceed ordered quantity");
        o.logged += q;
        if (d > asof) ++out.future_receipts;
        else o.receipts.emplace_back(d,q);
    });
    for (auto &[key,o] : order_map) {
        if (o.placed > asof) { ++out.future_orders; continue; }
        Line l{key,std::move(o),0,0,std::nullopt,{}};
        auto &s = out.suppliers[l.order.supplier];
        ++s.lines;
        auto &rs = l.order.receipts;
        std::sort(rs.begin(),rs.end());
        for (const auto &[d,q] : rs) {
            l.received += q;
            if (d <= l.order.promise) l.by_promise += q;
            if (l.received == l.order.qty) l.completed = d;
        }
        rs.clear();
        if (l.order.promise <= asof) {
            ++s.due;
            if (l.by_promise == l.order.qty) ++s.met;
        }
        if (l.completed) {
            ++s.completed;
            s.leads.push_back((*l.completed - l.order.placed).count());
            l.status = *l.completed > l.order.promise ? "complete_late" : "complete_on_time";
        } else if (l.order.promise < asof) {
            ++s.overdue; l.status = "open_overdue";
        } else if (l.order.promise == asof) {
            ++s.today; l.status = "open_due_today";
        } else {
            ++s.upcoming; l.status = "open_not_due";
        }
        out.lines.push_back(std::move(l));
    }
    std::sort(out.lines.begin(),out.lines.end(),[](const Line &a,const Line &b) {
        return std::tie(a.order.supplier,a.key) < std::tie(b.order.supplier,b.key);
    });
    for (auto &[_,s] : out.suppliers) std::sort(s.leads.begin(),s.leads.end());
    return out;
}

std::string json(std::string_view s) {
    constexpr char hex[] = "0123456789abcdef";
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '\\' || c == '"') { out.push_back('\\'); out.push_back(char(c)); }
        else if (c < 32 || c == 127) { out += "\\u00"; out.push_back(hex[c/16]); out.push_back(hex[c%16]); }
        else out.push_back(char(c));
    }
    return out + '"';
}

std::string percentile(const Supplier &s, size_t percent, const std::string &fallback) {
    if (s.leads.empty()) return fallback;
    return std::to_string(s.leads[(percent*s.leads.size()+99)/100-1]);
}

void report(std::ostream &out, const Report &r, bool machine) {
    if (!machine) {
        out << "End of " << format(r.asof) << ": excluded " << r.future_orders << " future order lines and "
            << r.future_receipts << " future receipts.\n";
        for (const auto &[name,s] : r.suppliers) {
            out << json(name) << ": " << s.met << '/' << s.due << " due promises met";
            if (s.due) out << " (" << std::fixed << std::setprecision(1) << 100.0*s.met/s.due << "%)";
            else out << " (n/a)";
            out << "; " << s.completed << " complete, " << s.overdue << " open overdue, " << s.today
                << " open due on cutoff, " << s.upcoming << " open not due; completed lead days p50="
                << percentile(s,50,"n/a") << " p90=" << percentile(s,90,"n/a") << '\n';
        }
        return;
    }
    out << "{\"as_of\":" << json(format(r.asof)) << ",\"future_orders\":" << r.future_orders
        << ",\"future_receipts\":" << r.future_receipts << ",\"suppliers\":[";
    bool first = true;
    for (const auto &[name,s] : r.suppliers) {
        out << (first ? "\n" : ",\n") << "{\"supplier\":" << json(name) << ",\"lines\":" << s.lines
            << ",\"promises_due\":" << s.due << ",\"promises_met\":" << s.met << ",\"on_time_percent\":";
        if (s.due) out << std::fixed << std::setprecision(4) << 100.0*s.met/s.due;
        else out << "null";
        out << ",\"completed\":" << s.completed << ",\"open_overdue\":" << s.overdue << ",\"open_due_today\":" << s.today
            << ",\"open_not_due\":" << s.upcoming << ",\"completed_lead_days_p50\":" << percentile(s,50,"null")
            << ",\"completed_lead_days_p90\":" << percentile(s,90,"null") << '}';
        first = false;
    }
    out << "],\"lines\":[";
    first = true;
    for (const auto &l : r.lines) {
        const auto &o = l.order;
        out << (first ? "\n" : ",\n") << "{\"supplier\":" << json(o.supplier) << ",\"po_id\":" << json(l.key.first)
            << ",\"line_id\":" << json(l.key.second) << ",\"ordered_on\":" << json(format(o.placed))
            << ",\"promised_on\":" << json(format(o.promise)) << ",\"status\":" << json(l.status)
            << ",\"ordered_quantity\":" << o.qty << ",\"received_quantity\":" << l.received
            << ",\"received_by_promise_as_of\":" << l.by_promise << ",\"completed_on\":";
        if (l.completed) out << json(format(*l.completed)) << ",\"lead_days\":" << (*l.completed-o.placed).count();
        else out << "null,\"lead_days\":null";
        out << '}';
        first = false;
    }
    out << "]}\n";
}

int main(int argc, char **argv) {
    try {
        std::map<std::string,std::string> opts;
        bool machine = false;
        for (int i = 1; i < argc; ++i) {
            std::string flag = argv[i];
            if (flag == "--help") {
                std::cout << "usage: leadtime --orders orders.csv --receipts receipts.csv --as-of YYYY-MM-DD [--json]\n";
                return 0;
            }
            if (flag == "--json" && !machine) { machine = true; continue; }
            if ((flag != "--orders" && flag != "--receipts" && flag != "--as-of") || i+1 == argc || opts.contains(flag))
                throw std::runtime_error("unexpected or incomplete option; see --help");
            opts[flag] = argv[++i];
        }
        if (opts.size() != 3) throw std::runtime_error("specify --orders, --receipts and --as-of");
        auto cutoff = parse_day(opts.at("--as-of"),"--as-of");
        std::ifstream orders(opts.at("--orders"),std::ios::binary), receipts(opts.at("--receipts"),std::ios::binary);
        if (!orders || !receipts) throw std::runtime_error("could not open orders or receipts CSV");
        report(std::cout,audit(orders,receipts,cutoff),machine);
        return std::cout ? 0 : 1;
    } catch (const std::exception &e) {
        std::cerr << "leadtime: " << e.what() << '\n';
        return 1;
    }
}
