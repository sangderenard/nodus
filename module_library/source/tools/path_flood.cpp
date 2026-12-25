#include "house/path_work.h"
#include "platform_thread.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

// path_flood (house/path_work.h): this instance's hands for path orders. Ports as the law worker's: "orders" in,
// "results" out, each a tensor holding a WorkItem or its WorkOutputs. A visit takes what there is room for and hands it
// to the row's threads; finished answers leave on a later visit. Nothing waits. It needs nothing but the order, so it
// may stand at the far end of a link. Status 2: not an order for this row; 3: the order does not read.
namespace {
using namespace studio::navigation;
class PathFlood final : public ITool {
    std::uint32_t wanted_{};            // threads; 0: a quarter of this machine's processors
    std::vector<std::jthread> threads_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::uint64_t> pending_,finished_;
    std::size_t running_{};
    std::atomic<bool> stop_{};
    std::uint64_t answer(std::uint64_t order) {
        nodus::link::WorkItem item;
        if(!nodus::link::decode_work(paths::take_bytes(order),item))return 0;
        const auto began=std::chrono::steady_clock::now();
        nodus::link::WorkOutputs out;out.id=item.id;out.status=2;
        if(item.definition==paths::flood_program) {
            paths::Order o;out.status=3;
            if(paths::read_order(item,o)) {
                const auto picture=paths::walk(o,[this]{return stop_.load();});
                if(stop_)return 0;
                out.state.push_back({item.outputs[0],paths::bytes_of(picture)});out.status=0;
            }
        }
        out.ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count();
        return paths::byte_tensor(nodus::link::encode_outputs(out));
    }
    void run() {
        nodus::platform::yield_to_the_rest();
        for(std::unique_lock lock(mutex_);;) {
            wake_.wait(lock,[&]{return stop_||!pending_.empty();});
            if(stop_)return;
            const auto order=pending_.front();pending_.pop_front();++running_;
            lock.unlock();
            const auto result=answer(order);
            lock.lock();
            --running_;
            if(result)finished_.push_back(result);
        }
    }
    std::size_t hands() const {return wanted_?wanted_:std::max(1u,std::thread::hardware_concurrency()/4);}
public:
    ~PathFlood() override { shutdown(); }
    const char* id_cstr() const noexcept override { return "path_flood"; }
    const char* name_cstr() const noexcept override { return "Path flood"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {
        {std::lock_guard lock(mutex_);stop_=true;}
        wake_.notify_all();
        threads_.clear();
        for(auto* all:{&pending_,&finished_}){for(const auto t:*all)nodus_tensor_destroy(t);all->clear();}
        stop_=false;running_=0;
    }
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {return paths::PathFloodSettings{wanted_}.serialize(out);}
    bool deserialize(InputArchive& in) override {
        paths::PathFloodSettings set;
        if(!set.deserialize(in))return false;
        shutdown();wanted_=set.threads;
        return true;
    }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t p) const override {
        if(!p)return {ToolPortKind::Argument,0.f,.5f,"orders",sizeof(std::uint64_t)};
        if(p==1)return {ToolPortKind::Return,1.f,.5f,"results",sizeof(std::uint64_t)};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded=true;
        if(!ctx.row_ports)return;
        const auto& p=*ctx.row_ports;
        std::lock_guard lock(mutex_);
        while(!finished_.empty()&&p.publish(p.host,1,&finished_.front(),sizeof(std::uint64_t)))finished_.pop_front();
        bool taken=false;
        for(std::uint64_t order{};pending_.size()+running_+finished_.size()<2*hands();order=0) {
            std::size_t bytes{};
            if(!p.consume(p.host,0,&order,sizeof(order),&bytes)||bytes!=sizeof(order))break;
            if(order){pending_.push_back(order);taken=true;}
        }
        if(!taken)return;
        while(threads_.size()<hands())threads_.emplace_back([this]{run();});
        wake_.notify_all();
    }
};
}
HOUSE_ROW_PLUGIN(new PathFlood)
