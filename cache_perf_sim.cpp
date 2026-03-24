#include <cstdio>
#include <cassert>
#include <cstdint>
#include <cmath>
#include <iostream>
#include <fstream>
#include <memory>
#include <vector>
#include <string>

#define MAX_ADDR_LEN 32

class Generic_Prefetcher {
private:
    // Prefetcher properties
    std::string prefetcher_name;
    uint32_t prefetcher_depth;

    bool stream_valid = 0;
    uint32_t next_block_address;

    struct prefetcher_cell {
        uint32_t block_address;
        
        struct prefetcher_cell *next = nullptr;
    };
    struct prefetcher_cell *prefetcher_head;

    struct prefetcher_cell *prev_cell, *next_cell;
    void construct_prefetcher_topology() {
        this->prev_cell = new prefetcher_cell {};
        this->prefetcher_head = this->prev_cell;

        for (int i = 1; i < prefetcher_depth; i++) {
            this->next_cell = new prefetcher_cell {};
            this->prev_cell->next = this->next_cell;
            this->prev_cell = this->next_cell;
        }

        this->prev_cell->next = this->prefetcher_head; // making circular
    };

public:
    Generic_Prefetcher(std::string prefetcher_name, int prefetcher_depth) {
        this->prefetcher_name = prefetcher_name;
        this->prefetcher_depth = prefetcher_depth;

        this->construct_prefetcher_topology();
    }

    bool buf_search_success(uint32_t search_block_address) {
        struct prefetcher_cell *test = this->prefetcher_head;
        do {
            if (test->block_address == search_block_address) {
                this->prefetcher_head = test->next; // changing head to the point the addr was found
                return true;
            }
            test = test->next;
        } while (test != prefetcher_head);
        return false;
    }

    void initiate_prefetch(bool stream_locked, int block_address) {
        struct prefetcher_cell *test = prefetcher_head;

        // stream_locked
        this->next_block_address = block_address + 1; // prefetching consequtive block
        do {
            if (test->block_address != this->next_block_address) { // prefetch until head
                test->block_address = this->next_block_address++;
            }

            test = test->next;
        } while (test != this->prefetcher_head);

        this->stream_valid = 1;

        // this->pretty_print_prefetcher_contents();
    }
    
    void pretty_print_prefetcher_contents() {
        struct prefetcher_cell *test = prefetcher_head;
        do {
            printf("next %p block_address %x\n", test, test->block_address);
            test = test->next;
        } while (test != prefetcher_head);
    }
};

class Generic_Cache {
private:
    std::shared_ptr<Generic_Cache> next_cache_level;

    // Cache properties
    std::string cache_name;
    uint32_t assoc, cache_size, block_size;
    uint32_t number_of_sets;
    uint32_t prefetcher_count;
    uint32_t prefetcher_depth;

    // Instruction breakdown template
    uint32_t block_offset_bits, block_address_bits;
    uint32_t index_bits, tag_bits;

    // Current instruction breakdown
    char instr_mode;
    std::string str_instr_address;
    uint32_t block_offset, block_address;
    uint32_t index, tag;

    // Elementary cache cell
    struct cache_block_cell {
        uint32_t tag;

        // metadata
        uint32_t  lru;
        bool valid = 0;
        bool dirty = 0;

        std::string address; // TODO: not really needed

        struct cache_block_cell *next = nullptr;
    };
    
    std::vector<struct cache_block_cell *> cache_sets;
    std::vector<class Generic_Prefetcher *> recent_prefetchers;
    
    void determine_addr_decode_strategy() {
        this->number_of_sets = (this->cache_size) / (this->assoc * this->block_size);

        this->block_offset_bits  = static_cast<uint32_t>(std::log2(this->block_size));
        this->block_address_bits = MAX_ADDR_LEN - this->block_offset_bits;

        this->index_bits = static_cast<uint32_t>(std::log2(this->number_of_sets));
        this->tag_bits   = this->block_address_bits - this->index_bits; 
    }

    struct cache_block_cell *prev_way, *next_way;
    void construct_cache_topology() {
        for (uint32_t cache_row = 0; cache_row < this->number_of_sets; cache_row++) { // Building cells for all sets
            this->prev_way = new cache_block_cell { .lru = 0 };
            this->cache_sets.push_back(this->prev_way);

            for (uint32_t cache_column = 1; cache_column < this->assoc; cache_column++) { // Building cells for all ways of each set
                this->next_way = new cache_block_cell { .lru = cache_column };
                this->prev_way->next = this->next_way;
                this->prev_way = this->next_way;
            }
        }
        delete prev_way;
    }

    void decode_request(std::string instruction) { // TODO: Better to use regex
        uint32_t instr_address;

        this->instr_mode = instruction.at(0);
        assert(this->instr_mode == 'r' or this->instr_mode == 'w');
        
        this->str_instr_address = instruction.substr(2);
        instr_address = std::stoul(this->str_instr_address, nullptr, 16);
        
        this->block_offset = instr_address & static_cast<uint32_t>(std::pow(2, this->block_offset_bits) - 1);
        instr_address >>= this->block_offset_bits;

        this->block_address = instr_address & static_cast<uint32_t>(std::pow(2, this->block_address_bits) - 1);

        this->index = instr_address & static_cast<uint32_t>(std::pow(2, this->index_bits) - 1);
        instr_address >>= this->index_bits;

        this->tag = instr_address & static_cast<uint32_t>(std::pow(2, this->tag_bits) - 1);
    }

    void update_way_lru_counters(uint32_t hit_lru) {
        for (struct cache_block_cell *cache_block = this->cache_sets[this->index]; cache_block != nullptr; cache_block = cache_block->next) {
            if (cache_block->lru < hit_lru)
                cache_block->lru++;
            else if (cache_block->lru == hit_lru)
                cache_block->lru = 0;
        }
    }

    bool cache_access_success() {
        for (struct cache_block_cell *cache_block = this->cache_sets[this->index]; cache_block != nullptr; cache_block = cache_block->next) {
            if (cache_block->tag != this->tag)
                continue;

            if (not cache_block->valid)
                break;

            if (this->instr_mode == 'w')
                cache_block->dirty = true;

            this->update_way_lru_counters(cache_block->lru);
            printf("%s HIT (dirty=%b, lru=%d)\n", this->cache_name.c_str(), cache_block->dirty, cache_block->lru);

            return true;
        }

        if (this->instr_mode == 'r') this->cache_read_misses++;
        if (this->instr_mode == 'w') this->cache_write_misses++;

        return false;
    }

    void cache_miss_handler(bool pref_hit = 0) {
        struct cache_block_cell *cache_block;
        for (cache_block = this->cache_sets[this->index]; cache_block != nullptr; cache_block = cache_block->next) {
            if (cache_block->lru != this->assoc-1) // locate victim block
                continue;

            if (not cache_block->valid)
                break;

            if (not cache_block->dirty)
                break;
            
            printf("%s evict (tag=%x, index=%x) - %s\n", this->cache_name.c_str(), cache_block->tag, this->index, this->str_instr_address.c_str());
            if (this->next_cache_level) {
                this->next_cache_level->data_request(std::string("w ") + cache_block->address);
                this->cache_next_level_writebacks++;
            }
            else { // last level of cache, write to memory (memory doesn't exist)
                printf("%s w to MEM %s\n", this->cache_name.c_str(), cache_block->address.c_str());
                this->total_memory_traffic++;
            }
            break;
        }

        if (not pref_hit) {
            if (this->next_cache_level) {
                    printf("%s to next level - r %s\n", this->cache_name.c_str(), this->str_instr_address.c_str());
                this->next_cache_level->data_request(std::string("r ") + this->str_instr_address);
            }
            else {
                printf("%s to MEM - r %s\n", this->cache_name.c_str(), this->str_instr_address.c_str());
                this->total_memory_traffic++;
            }
        }
        else {
            printf("%s gets block from prefetcher\n", cache_name.c_str());
        }

        // "Bring" data from next level(cache or memory) or from prefetcher
        cache_block->tag = this->tag;
        cache_block->valid = true;
        cache_block->dirty = (instr_mode == 'w');
        cache_block->address = this->str_instr_address;
        this->update_way_lru_counters(cache_block->lru);
        printf("%s installs block (dirty=%b, lru=%d)\n", this->cache_name.c_str(), cache_block->dirty, cache_block->lru);
    }

public:
    // Stats
    uint32_t cache_reads = 0, cache_read_misses = 0;
    uint32_t cache_next_level_writebacks = 0;
    uint32_t cache_writes = 0, cache_write_misses = 0;
    uint32_t cache_miss_rate = 0;
    uint32_t cache_prefetches = 0;
    uint32_t cache_next_level_reads = 0;
    uint32_t total_memory_traffic = 0;

    Generic_Cache(std::string cache_name, uint32_t cache_size, uint32_t block_size, uint32_t assoc, uint32_t prefetcher_count, uint32_t prefetcher_depth) {
        this->cache_name = cache_name;
        this->cache_size = cache_size;
        this->block_size = block_size;
        this->assoc      = assoc;
        this->prefetcher_count = prefetcher_count;
        this->prefetcher_depth = prefetcher_depth;

        this->determine_addr_decode_strategy();
        this->construct_cache_topology();

        if (this->prefetcher_count != 0)
            this->instantiate_prefetchers(prefetcher_count);
    }

    void connect(std::shared_ptr<Generic_Cache> cache_ptr) {
        this->next_cache_level = cache_ptr;
    }

    void instantiate_prefetchers(uint32_t prefetcher_count) {
        std::string prefetcher_name;
        for (uint32_t i = 0; i < prefetcher_count; i++) {
            prefetcher_name = std::string("pref ") + std::to_string(i);
            recent_prefetchers.push_back(new Generic_Prefetcher(prefetcher_name, prefetcher_depth));
        }
    }

    bool search_prefetchers(uint32_t search_block_address) {
        for (int i = 0; i < prefetcher_count; i++) {
            if (not recent_prefetchers[i]->buf_search_success(search_block_address))
                continue;

            // update recency
            this->recent_prefetchers.insert(this->recent_prefetchers.begin(), this->recent_prefetchers[i]);
            this->recent_prefetchers.erase(this->recent_prefetchers.begin() + i + 1);

            return true;
        }
        return false;
    }

    void data_request(std::string instruction) {
        this->decode_request(instruction); // sets up local vars

        // debug print
        printf("%s %c request(tag=%x, index=%x)\n", this->cache_name.c_str(), this->instr_mode, this->tag, this->index);
        if (this->instr_mode == 'r') this->cache_reads++;
        if (this->instr_mode == 'w') this->cache_writes++;

        if (prefetcher_count == 0) {
            if(not this->cache_access_success())
                this->cache_miss_handler(0);

            return;
        }

        bool prefetcher_hit = this->search_prefetchers(this->block_address);

        if (prefetcher_hit) {
            if (not this->cache_access_success())
                this->cache_miss_handler(1); // install from prefetcher
            recent_prefetchers[0]->initiate_prefetch(1, this->block_address);
        }
        else
            if (not this->cache_access_success()) {
                this->cache_miss_handler(0);
                recent_prefetchers[prefetcher_count-1]->initiate_prefetch(0, this->block_address);
            }
    }

    void pretty_print_cache_contents() {
        uint32_t index = 0;
        for(struct cache_block_cell *first_way: this->cache_sets) {
            printf("Set %x\n", index++);
            for (struct cache_block_cell *cache_block = first_way; cache_block != nullptr; cache_block = cache_block->next) {
                printf("(valid %b tag %x dirty %b lru %d)\n", cache_block->valid, cache_block->tag, cache_block->dirty, cache_block->lru);
            }
            printf("\n\n");
        }
    }
};

int main(int argc, char **argv) {
    // File handling
    std::fstream trace_file_handle;
    std::string line;
    uint32_t line_number = 0;

    uint32_t block_size = std::stoi(argv[1]);
    uint32_t l1_size = std::stoul(argv[2]);
    uint32_t l1_assoc = std::stoi(argv[3]);
    uint32_t l2_size = std::stoul(argv[4]);
    uint32_t l2_assoc = std::stoi(argv[5]);
    uint32_t pref_n = std::stoi(argv[6]);
    uint32_t pref_m = std::stoi(argv[7]);
    char* trace_file_name = argv[8];

    // Cache initialisation
    std::shared_ptr<Generic_Cache> l1_cache = std::make_shared<Generic_Cache>("L1", l1_size, block_size, l1_assoc, pref_n, pref_m);

    if (l2_size != 0) {
        std::shared_ptr<Generic_Cache> l2_cache = std::make_shared<Generic_Cache>("L2", l2_size, block_size, l2_assoc, pref_n, pref_m);
        l1_cache->connect(l2_cache);
    }

    trace_file_handle.open(trace_file_name, std::ios::in);
    if (!trace_file_handle.is_open()) {
        std::cout << "Whoops, it's a good idea to check the file path" << std::endl;
        return 1;
    }

    while (std::getline(trace_file_handle, line)) {
        printf("%d - %s\n", ++line_number, line.c_str());
        l1_cache->data_request(line);
        printf("\n");
        if (line_number == 5)
            break;
    }
    trace_file_handle.close();

    return 0;
}

// Need to:
// output way number in the debug print
// output stats of the system
// Fix loop var names
// Use only cout & cerr & no printf
// implement an actual circular buffer for prefetcher
// Need to implement WT/WA configurablity to each cache

