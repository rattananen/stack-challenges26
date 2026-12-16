#include <iostream>
#include <cstdint>
#include <map>
#include <vector>
#include <deque>
#include <spanstream>
#include <string>
#include <format>
#include <charconv>
#include <array>
#include <fstream>
#include <algorithm>
#include <numeric>

enum ErrorCode
{
	noerror,
	fail_make_pool,
	fail_alloc,
	fail_parse,
	fail_parse_thread_id,
	fail_unknown_op,
	fail_deadlock
};

using Addr = size_t;
using Time = size_t;
using ThreadId = size_t;

struct HeapPool {

	// allocate first fit contiguous range. it better, if let caller manage rounding size.
	int alloc(Addr& addr, size_t size) {
		for (auto it = m_free.begin(); it != m_free.end(); ++it) {
			if (it->second >= size) {
				addr = it->first;
				size_t remain = it->second - size;
				m_free.erase(it);
				if (remain > 0) {
					m_free[addr + size] = remain;
				}
				return 0;
			}
		}
		return ErrorCode::fail_alloc;
	}

	void free(Addr addr, size_t size) {
		auto next = m_free.lower_bound(addr); //search highter addr free space closest to input
		if (next != m_free.begin()) { //fragment append here 
			auto prev = std::prev(next);
			if (prev->first + prev->second == addr) { //merge with previous block if they are connected, this is must have even it's not in the challenge rule or program will be bug  
				addr = prev->first;
				size += prev->second;
				m_free.erase(prev);
			}
		}
		if (next != m_free.end() && addr + size == next->first) { //merge with next block if they are connected
			size += next->second;
			m_free.erase(next);
		}

		m_free[addr] = size;
	}

	std::map<Addr, size_t> m_free; //store free space
};

int make_heap(HeapPool& pool, size_t size) {
	if (size == 0) {
		return ErrorCode::fail_make_pool;
	}
	pool.m_free[0] = size; //init free block at lowest address
	return 0;
}

struct Op {
	enum Type
	{
		unknown,
		alloc,
		free
	};
	Time t;
	ThreadId tid;
	size_t size;//use when type == alloc only
	int type;
	size_t order;
};

int to_op_type(std::string_view in) {
	if (in == "A") {
		return Op::Type::alloc;
	}
	else if (in == "F") {
		return Op::Type::free;
	}
	return 0;
}

std::string_view to_op_str(int in) {
	switch (in) {
	case Op::Type::alloc:
		return "A";
	case Op::Type::free:
		return "F";
	default:
		return "U";
	}
}

std::ostream& operator<<(std::ostream& os, const Op& op) {
	if (op.type == Op::Type::alloc) {
		os << std::format("{:<2} T{:<2} A {}", op.t, op.tid, op.size);
	}
	else if (op.type == Op::Type::free) {
		os << std::format("{:<2} T{:<2} F", op.t, op.tid);
	}
	else {
		os << "unknown op";
	}
	return os;
}

std::ostream& operator<<(std::ostream& os, const std::deque<Op>& ops) {
	for (auto& op : ops) {
		os << op << "\n";
	}
	return os;
}

std::ostream& operator<<(std::ostream& os, const std::vector<Op>& ops) {
	for (auto& op : ops) {
		os << op << "\n";
	}
	return os;
}

struct MemBlock {
	Addr addr;
	size_t size; //rounded size
};

struct Thread { // aka. task
	std::vector<MemBlock> stack;
	std::deque<Op> q;
	int64_t cost = 0;
};

using Tasks = std::map<ThreadId, Thread>;

void make_tasks(Tasks& to, const std::vector<Op>& ops) {
	for (auto& op : ops) {
		to[op.tid].q.push_back(op);
	}
}

struct Kernel {
	int prepare(size_t h) {
		return make_heap(mem, h);
	}
	//this scheduler is design for keep running forever but we need result, it's reason why unfinished and completed were added
	int run(Tasks& tasks) {
		while (true) { //maybe simulate scheduler
			do_free_request();

			size_t unfinished = 0;
			auto active_n = do_active_threads(tasks, unfinished);

			if (unfinished == 0) {
				return 0; //all done
			}

			size_t completed = 0;
			int err = execute_actived(completed);
			if (err) {
				return err;
			}

			//every remaining thread is blocked and no free is pending, so nothing can change anymore
			if (completed == 0 && active_n == unfinished) {
				return ErrorCode::fail_deadlock;
			}

			tick++;
		}
	}
	int execute_actived(size_t& completed) {
		for (auto* th : active_threads) {
			int err = execute_op(*th, th->q.front());
			if (err == ErrorCode::fail_alloc) {//fail_alloc can still handle
				continue;
			}
			else if (err) {
				return err; //something went wrong
			}
			th->q.pop_front();//success pop op
			completed++;
		}
		return 0;
	}
	int execute_op(Thread& th, const Op& op) {
		switch (op.type) {
			case Op::Type::alloc:
				return execute_op_alloc(th, op);
			case Op::Type::free:
				return execute_op_free(th);
			default:
				return ErrorCode::fail_unknown_op;
		}
	}
	int execute_op_alloc(Thread& th, const Op& op) {
		MemBlock block{ 0, round(op.size) };
		int err = mem.alloc(block.addr, block.size);
		if (err) {
			return err;
		}
		th.stack.push_back(block);
		th.cost += tick - op.t + 1;
		return 0;
	}
	int execute_op_free(Thread& th) {
		free_request.push_back(th.stack.back());
		th.stack.pop_back();
		return 0;
	}
	void do_free_request() {
		for (auto& req : free_request) {
			mem.free(req.addr, req.size);
		}
		free_request.clear();
	}

	size_t do_active_threads(Tasks& tasks, size_t& unfinished) {
		active_threads.clear();
		for (auto& [tid, th] : tasks) {
			if (th.q.empty()) {
				continue;
			}
			unfinished++;
			if (th.q.front().t <= tick) {
				active_threads.push_back(&th);
			}
		}

		auto n = active_threads.size();

		if (n > 0) {
			// sort for keep execute in order following inputs
			std::sort(active_threads.begin(), active_threads.end(), +[](const Thread* a, const Thread* b) { return a->q.front().order < b->q.front().order; });
		}

		return n;
	}

	size_t round(size_t s) {
		return (s + 7) / 8 * 8;
	}

	void clear() { //reset state
		mem.m_free.clear();
		free_request.clear();
		tick = 1;
	}
	std::vector<MemBlock> free_request;
	std::vector<Thread*> active_threads;
	HeapPool mem;
	Time tick = 1;
};


struct Input {
	std::vector<Op> q;
	size_t h;
};

std::ostream& operator<<(std::ostream& os, const Input& in) {
	return os << std::format("H = {}\n", in.h) << in.q;
}

struct Parser {
	int operator()(std::istream& is, Input& to) {
		std::getline(is, line_buf);
		std::spanstream line_s{ line_buf };
		line_s >> to.h;// H
		if (line_s.fail()) {
			return ErrorCode::fail_parse;
		}
		while (std::getline(is, line_buf)) {
			if (line_buf.find_first_not_of(" \t\r") == std::string::npos) {
				continue; //blank line
			}
			line_s.clear();
			line_s.span(line_buf);
			line_s >> op_buf.t >> str_buf;
			int err = parseThreadId(op_buf.tid, str_buf);
			if (err) {
				return err;
			}
			line_s >> str_buf;
			op_buf.type = to_op_type(str_buf);
			if (op_buf.type == Op::Type::unknown) {
				return ErrorCode::fail_parse;
			}
			else if (op_buf.type == Op::Type::alloc) {
				line_s >> op_buf.size;
			}
			else {
				op_buf.size = 0;
			}
			if (line_s.fail()) {
				return ErrorCode::fail_parse;
			}
			op_buf.order = to.q.size();//order in input
			to.q.push_back(op_buf);
		}

		return 0;
	}
	int parseThreadId(ThreadId& tid, std::string_view str) {
		str.remove_prefix(std::min(str.find_first_not_of("T"), str.size()));
		if (std::from_chars(str.data(), str.data() + str.size(), tid).ec != std::errc{}) {
			return ErrorCode::fail_parse_thread_id;
		}
		return 0;
	}
	Op op_buf;
	std::string str_buf;
	std::string line_buf;
};

struct Resolver {

	int64_t last_result() const {
		return m_last_result;
	}

	void clear() {
		k.clear();
		tasks.clear();
		m_last_result = -1;
	}

	int operator()(const Input& in) {
		clear();
		make_tasks(tasks, in.q);
		int err = k.prepare(in.h);
		if (err) {
			return err;
		}
		err = k.run(tasks);
		if (err == ErrorCode::fail_deadlock) {
			return 0; //can never finish is a valid answer, keep result = -1
		}
		if (err) {
			return err;
		}
		m_last_result = std::transform_reduce(tasks.begin(), tasks.end(), int64_t{ 0 },std::plus{}, +[](Tasks::value_type& item) { return item.second.cost; });
		return 0;
	}

	Kernel k;
	Tasks tasks;
	int64_t m_last_result;
};

struct Test {
	std::string file;
	int64_t expect;
};

int cmd_test() {
	std::array<Test, 7> test_suits{ {
		{ "test1.txt", 6 },
		{ "test2.txt", 9 },
		{ "test3.txt", 8 },
		{ "test4.txt", -1 },
		{ "test5.txt", -1 },
		{ "test6.txt", -1 },
		{ "test7.txt", 7 }
	} };

	std::ifstream ifs;

	Parser ps{};
	Input in{};
	Resolver rs{};

	for (auto& test : test_suits) {
		in.q.clear();
		ifs.close();
		ifs.open(test.file);
		if (!ifs.is_open()) {
			std::cerr << std::format("cann't opern file={}\n", test.file);
			return 1;
		}

		int err = ps(ifs, in);
		if (err) {
			std::cerr << std::format("parse error code={}\n", err);
			return 1;
		}

		std::cout << in;

		err = rs(in);
		if (err) {
			std::cerr << std::format("resolve error code={}\n", err);
			return 1;
		}

		std::cout << std::format("expect={:<2} ans={:<2} {}\n\n", test.expect, rs.last_result(), rs.last_result() == test.expect ? "ok":"fail");
	}
	return 0;
}

int cmd_with_input() {
	std::array<std::string, 3> infiles{ {
		{ "in1.txt" },
		{ "in2.txt" },
		{ "in3.txt" }
	} };

	std::ifstream ifs;

	Parser ps{};
	Input in{};
	Resolver rs{};
	int i = 0;
	for (auto& f : infiles) {
		in.q.clear();
		ifs.close();
		ifs.open(f);
		if (!ifs.is_open()) {
			std::cerr << std::format("cann't opern file={}\n", f);
			return 1;
		}

		int err = ps(ifs, in);
		if (err) {
			std::cerr << std::format("parse error code={}\n", err);
			return 1;
		}

		err = rs(in);
		if (err) {
			std::cerr << std::format("resolve error code={}\n", err);
			return 1;
		}

		std::cout << std::format("#{:<2} output={}\n", ++i, rs.last_result());
	}
	return 0;
}

int cmd(std::string_view use_input) {
	if (use_input == "1") {
		return cmd_with_input();
	}
	return cmd_test();
}

constexpr auto help_text = R"(usage:
    <exetable name> [int:use input, 1 = use (default:0)]
)";

int main(int argc, char** argv) {
	switch (argc) {
	case 1:
		return cmd("0");
	case 2:
		return cmd(argv[1]);
	default:
		std::cerr << std::format("invalid arguments\n====================\n{}", help_text);
		return 1;
	}

	return 0;
}