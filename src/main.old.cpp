#include <algorithm>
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

enum ErrorCode
{
	noerror,
	fail_make_pool,
	fail_alloc,
	fail_parse,
	fail_parse_thread_id,
	fail_max_tick,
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
	size_t order; //position in input, decides turn order within a tick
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

struct Thread {
	std::vector<MemBlock> stack;
	std::deque<Op> q;
	size_t cost = 0;
};

using Tasks = std::map<ThreadId, Thread>;

// split input into one queue per thread, keep input order
Tasks make_tasks(const std::vector<Op>& ops) {
	Tasks tasks;
	for (auto& op : ops) {
		tasks[op.tid].q.push_back(op); //creates the thread on first use
	}
	return tasks;
}

struct Kernel {
	int prepare(size_t h) {
		return make_heap(mem, h);
	}
	// run until every thread is finished, return fail_deadlock if some operation can never complete
	int run(Tasks& tasks) {
		std::vector<Thread*> active;
		while (true) {
			do_free_request(); //blocks freed in previous tick return to the pool

			active.clear();
			bool has_future = false;
			Time next_time = 0; //earliest timestamp of threads that are not active yet
			for (auto& [tid, th] : tasks) {
				if (th.q.empty()) {
					continue;
				}
				Time t = th.q.front().t;
				if (t <= tick) {
					active.push_back(&th);
				}
				else if (!has_future || t < next_time) {
					has_future = true;
					next_time = t;
				}
			}

			if (active.empty() && !has_future) {
				return 0; //all done
			}

			std::sort(active.begin(), active.end(), [](const Thread* a, const Thread* b) {
				return a->q.front().order < b->q.front().order;
				});

			bool progressed = false;
			for (auto* th : active) {
				progressed |= step(*th);
			}

			if (progressed) {
				tick++;
			}
			else if (has_future) {
				tick = next_time; //nothing can change before the next thread wakes up, skip idle ticks
			}
			else {
				return ErrorCode::fail_deadlock; //every remaining thread is blocked and no free is pending
			}
		}
	}

	// try next operation of the thread, return false if it is blocked
	bool step(Thread& th) {
		const Op& op = th.q.front();
		if (op.type == Op::Type::alloc) {
			MemBlock block{ 0, round(op.size) };
			if (mem.alloc(block.addr, block.size)) {
				return false;
			}
			th.stack.push_back(block);
			th.cost += tick - op.t + 1;
		}
		else {
			free_request.push_back(th.stack.back()); //input guarantees there is a block to free
			th.stack.pop_back();
		}
		th.q.pop_front();
		return true;
	}

	void do_free_request() {
		for (auto& req : free_request) {
			mem.free(req.addr, req.size);
		}
		free_request.clear();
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
		line_s >> to.h;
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
			op_buf.order = to.q.size();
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

struct Test {
	std::string file;
	int64_t expect;
};

// simulate one input file, answer is total cost or -1 if it can never finish
int solve(const std::string& file, int64_t& answer) {
	std::ifstream ifs{ file };
	if (!ifs.is_open()) {
		std::cerr << std::format("can't open file={}\n", file);
		return 1;
	}

	Parser ps{};
	Input in{};
	int err = ps(ifs, in);
	if (err) {
		std::cerr << std::format("parse error code={}\n", err);
		return err;
	}

	Kernel k{};
	err = k.prepare(in.h);
	if (err) {
		std::cerr << std::format("init kernel error code={}\n", err);
		return err;
	}

	Tasks tasks = make_tasks(in.q);
	if (k.run(tasks) == ErrorCode::fail_deadlock) {
		answer = -1;
		return 0;
	}

	answer = 0;
	for (auto& [tid, th] : tasks) {
		answer += th.cost;
	}
	return 0;
}

int main(int argc, char** argv) {
	// main <file>: print the answer of that file
	if (argc > 1) {
		int64_t answer = 0;
		if (solve(argv[1], answer)) {
			return 1;
		}
		std::cout << answer << "\n";
		return 0;
	}

	// no argument: run the tests
	std::array<Test, 7> test_suits{ {
		{ "test1.txt", 6 },
		{ "test2.txt", 9 },
		{ "test3.txt", 8 },
		{ "test4.txt", -1 },
		{ "test5.txt", -1 },
		{ "test6.txt", -1 },
		{ "test7.txt", 7 }
	} };

	bool ok = true;
	for (auto& test : test_suits) {
		int64_t answer = 0;
		if (solve(test.file, answer)) {
			return 1;
		}
		bool pass = answer == test.expect;
		ok &= pass;
		std::cout << std::format("{} {} answer={} expect={}\n", pass ? "PASS" : "FAIL", test.file, answer, test.expect);
	}

	std::cout << (ok ? "ok\n" : "failed\n");
	return ok ? 0 : 1;
}
