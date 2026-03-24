#include <cstdint>
#include <cmath>
#include <cassert>
#include <iostream>
#include <fstream>
#include <memory>
#include <vector>
#include <string>
#include <algorithm>
#include <iomanip>

#define MAX_ADDR_LEN 32

struct cache_block_cell {
    uint32_t tag;

    // metadata
    bool valid;
    bool dirty;
    uint32_t lru;
    
    // init
    cache_block_cell() : tag(0), valid(false), dirty(false), lru(0) {}
};

struct stream_buffer_cell {
    std::vector<uint32_t> blocks;

    // metadata
    bool valid;
    uint32_t lru;
    uint32_t head;
    
    // init
    stream_buffer_cell(int m) : blocks(m), valid(false), lru(0), head(0) {}
};

class Generic_Cache {
public:
    // Cache properties
    std::string cache_name;
    uint32_t assoc, size, blocksize;
    uint32_t num_sets;
    uint32_t global_lru; // IDK
    std::vector<std::vector<cache_block_cell>> cache_sets;

    // Instruction breakdown template
    uint32_t num_block_offset_bits, num_block_address_bits;
    uint32_t num_index_bits, num_tag_bits;

    // Current instruction breakdown
    char instr_mode;
    uint32_t instr_address;
    std::string str_instr_address;
    uint32_t block_offset, block_address;
    uint32_t index, tag;

    // Prefetcher Properties
    uint32_t pref_count, pref_depth;
    uint32_t sb_global_lru; // IDK
    std::vector<stream_buffer_cell> pref_buffers;


    void initialise_member_vars() {
        this->global_lru = 0;
        this->sb_global_lru = 0;
        this->cache_reads = this->cache_read_misses = this->cache_writes = this->cache_write_misses = this->cache_writebacks = 0;
        this->prefetches = 0;
        this->prefetch_reads = this->prefetch_read_misses = 0;
        this->demand_reads = this->demand_read_misses = 0;

        this->next_cache_level = nullptr;
    }

    void determine_addr_decode_strategy() {
        this->num_sets = (this->size) / (this->assoc * this->blocksize);

        this->num_block_offset_bits  = static_cast<uint32_t>(std::log2(this->blocksize));
        this->num_block_address_bits = MAX_ADDR_LEN - this->num_block_offset_bits;

        this->num_index_bits = static_cast<uint32_t>(std::log2(this->num_sets));
        this->num_tag_bits   = this->num_block_address_bits - this->num_index_bits; 
    }

    void construct_cache_topology() {
        this->cache_sets.resize(this->num_sets, std::vector<cache_block_cell>(this->assoc));
    }

    void instantiate_prefetchers() {
        for (uint32_t i = 0; i < pref_count; i++) {
            pref_buffers.push_back(stream_buffer_cell(pref_depth));
        }
    }

    void decode_request(std::string instruction) {
        this->instr_mode = instruction.at(0);
        assert(this->instr_mode == 'r' or this->instr_mode == 'w');

        this->str_instr_address = instruction.substr(2);
        uint32_t instr_address = std::stoul(this->str_instr_address, nullptr, 16);

        this->block_offset = instr_address & static_cast<uint32_t>(std::pow(2, this->num_block_offset_bits) - 1);
        instr_address >>= this->num_block_offset_bits;

        this->block_address = instr_address & static_cast<uint32_t>(std::pow(2, this->num_block_address_bits) - 1);

        this->index = instr_address & static_cast<uint32_t>(std::pow(2, this->num_index_bits) - 1);
        instr_address >>= this->num_index_bits;

        this->tag = instr_address & static_cast<uint32_t>(std::pow(2, this->num_tag_bits) - 1);

        this->instr_address = std::stoul(this->str_instr_address, nullptr, 16);
    }

    int find_block(uint32_t index, uint32_t tag) {
        for (uint32_t i = 0; i < assoc; i++) {
            if (this->cache_sets[index][i].valid && this->cache_sets[index][i].tag == tag) {
                return i;
            }
        }
        return -1;
    }
    
    int find_invalid_block(uint32_t index) {
        for (uint32_t i = 0; i < this->assoc; i++) {
            if (not this->cache_sets[index][i].valid) {
                return i;
            }
        }
        return -1;
    }
    
    int find_lru_block(uint32_t index) {
        int lru_way = 0;
        uint32_t min_lru = this->cache_sets[index][0].lru;
        
        for (uint32_t i = 1; i < this->assoc; i++) {
            if (this->cache_sets[index][i].lru < min_lru) {
                min_lru = this->cache_sets[index][i].lru;
                lru_way = i;
            }
        }
        return lru_way;
    }
    
    void update_lru(uint32_t index, int way) {
        this->cache_sets[index][way].lru = ++this->global_lru;
    }
    
    int check_pref_buffers(uint32_t block_address) {
        int hit_idx = -1;
        uint32_t max_lru = 0;
        
        for (uint32_t i = 0; i < pref_count; i++) {
            if (not this->pref_buffers[i].valid) continue;
            
            for (uint32_t j = 0; j < pref_depth; j++) {
                int idx = (this->pref_buffers[i].head + j) % pref_depth;
                if (this->pref_buffers[i].blocks[idx] == block_address) {
                    // Found a hit - check if this is more recent than previous hits
                    if (hit_idx < 0 || this->pref_buffers[i].lru > max_lru) {
                        hit_idx = i;
                        max_lru = this->pref_buffers[i].lru;
                    }
                    break; // Stop checking this buffer once we find a hit
                }
            }
        }
        return hit_idx;
    }
    
    void update_sb_lru(int sb_idx) {
        this->pref_buffers[sb_idx].lru = ++this->sb_global_lru;
    }
    
    int get_lru_stream_buffer() {
        int lru_idx = 0;
        uint32_t min_lru = this->pref_buffers[0].lru;
        
        for (uint32_t i = 1; i < pref_count; i++) {
            if (not this->pref_buffers[i].valid) return i;
            if (this->pref_buffers[i].lru < min_lru) {
                min_lru = this->pref_buffers[i].lru;
                lru_idx = i;
            }
        }
        return lru_idx;
    }
    
    void create_prefetch_stream(uint32_t block_addr) {
        int sb_idx = this->get_lru_stream_buffer();
        this->pref_buffers[sb_idx].valid = true;
        this->pref_buffers[sb_idx].head = 0;
        
        for (uint32_t i = 0; i < pref_depth; i++) {
            pref_buffers[sb_idx].blocks[i] = block_addr + 1 + i;
            if (this->next_cache_level) {
                this->next_cache_level->read((block_addr + 1 + i) << this->num_block_offset_bits, true);
            }
            prefetches++;
        }
        update_sb_lru(sb_idx);
    }
    
    void advance_stream_buffer(int sb_idx, uint32_t hit_block_addr) {
        int hit_offset = -1;
        for (uint32_t i = 0; i < pref_depth; i++) {
            int idx = (pref_buffers[sb_idx].head + i) % pref_depth;
            if (pref_buffers[sb_idx].blocks[idx] == hit_block_addr) {
                hit_offset = i;
                break;
            }
        }
        
        if (hit_offset < 0) return;
        
        int blocks_to_advance = hit_offset + 1;
        
        // Get the last block address before advancing
        int old_tail_idx = (pref_buffers[sb_idx].head + pref_depth - 1) % pref_depth;
        uint32_t last_block = pref_buffers[sb_idx].blocks[old_tail_idx];
        
        // Advance head
        pref_buffers[sb_idx].head = (pref_buffers[sb_idx].head + blocks_to_advance) % pref_depth;
        
        // Fill in new blocks at the tail
        for (int i = 0; i < blocks_to_advance; i++) {
            int idx = (old_tail_idx + 1 + i) % pref_depth;
            pref_buffers[sb_idx].blocks[idx] = last_block + 1 + i;
            if (this->next_cache_level) {
                this->next_cache_level->read((last_block + 1 + i) << this->num_block_offset_bits, true);
            }
            this->prefetches++;
        }
        
        update_sb_lru(sb_idx);
    }
    
    void allocate_block(uint32_t addr, bool is_write, bool is_prefetch, bool from_stream_buffer) {
        
        // Find invalid block first
        int way = find_invalid_block(this->index);
        
        // If no invalid block, use LRU
        if (way < 0) {
            way = find_lru_block(this->index);
            
            // Evict if needed
            if (this->cache_sets[this->index][way].valid && this->cache_sets[this->index][way].dirty) {
                uint32_t victim_addr = (this->cache_sets[this->index][way].tag << this->num_tag_bits) | (this->index << this->num_block_offset_bits);
                if (this->next_cache_level) {
                    this->next_cache_level->write(victim_addr, false);
                }
                this->cache_writebacks++;
            }
        }
        
        // Install new block
        this->cache_sets[this->index][way].tag = tag;
        this->cache_sets[this->index][way].valid = true;
        this->cache_sets[this->index][way].dirty = is_write;
        this->update_lru(this->index, way);
        
        // Fetch from next level if not from stream buffer
        if (!from_stream_buffer && next_cache_level) {
            next_cache_level->read(addr, is_prefetch);
        }
    }

    void read(uint32_t instr_address, bool is_prefetch) {
        if (is_prefetch) {
            this->prefetch_reads++;
        } else {
            this->cache_reads++;
            this->demand_reads++;
        }

        int way = find_block(this->index, this->tag);
        
        if (way >= 0) {
            // Cache hit
            update_lru(this->index, way);
            
            // Only advance stream buffer if we're NOT doing a prefetch
            // hit in cache AND hit in stream buffer
            if (this->pref_count > 0 && !is_prefetch) {
                int sb_idx = check_pref_buffers(this->block_address);
                if (sb_idx >= 0) {
                    advance_stream_buffer(sb_idx, this->block_address);
                }
            }
        } else {
            // Cache miss - check stream buffers
            int sb_idx = -1;
            if (this->pref_count > 0 && !is_prefetch) {
                sb_idx = check_pref_buffers(this->block_address);
            }
            
            if (sb_idx >= 0) {
                // Hit in stream buffer - don't count as miss
                allocate_block(instr_address, false, is_prefetch, true);
                advance_stream_buffer(sb_idx, this->block_address);
            } else {
                // Miss everywhere
                if (is_prefetch) {
                    this->prefetch_read_misses++;
                } else {
                    this->cache_read_misses++;
                    this->demand_read_misses++;
                }
                
                allocate_block(instr_address, false, is_prefetch, false);
                
                if (this->pref_count > 0 && !is_prefetch) {
                    create_prefetch_stream(this->block_address);
                }
            }
        }
    }

    void write(uint32_t instr_address, bool is_prefetch) {
        if (!is_prefetch) {
            this->cache_writes++;
        }
        
        int way = find_block(this->index, this->tag);
        
        if (way >= 0) {
            // Cache hit
            this->cache_sets[this->index][way].dirty = true;
            update_lru(this->index, way);
            
            // hit in cache AND hit in stream buffer
            if (this->pref_count > 0 && !is_prefetch) {
                int sb_idx = check_pref_buffers(this->block_address);
                if (sb_idx >= 0) {
                    advance_stream_buffer(sb_idx, this->block_address);
                }
            }
        } else {
            // Cache miss - check stream buffers
            int sb_idx = -1;
            if (this->pref_count > 0 && !is_prefetch) {
                sb_idx = check_pref_buffers(this->block_address);
            }
            
            if (sb_idx >= 0) {
                // Hit in stream buffer - don't count as miss
                allocate_block(instr_address, true, is_prefetch, true);
                advance_stream_buffer(sb_idx, this->block_address);
            } else {
                // Miss everywhere
                this->cache_write_misses++;
                
                allocate_block(instr_address, true, is_prefetch, false);
                
                if (this->pref_count > 0 && !is_prefetch) {
                    create_prefetch_stream(this->block_address);
                }
            }
        }
    }

    Generic_Cache* next_cache_level;

    // Stats
    uint64_t cache_reads, cache_read_misses, cache_writes, cache_write_misses, cache_writebacks;
    uint64_t prefetches;
    uint64_t prefetch_reads, prefetch_read_misses;
    uint64_t demand_reads, demand_read_misses;

    Generic_Cache(std::string cache_name, uint32_t size, uint32_t blocksize, uint32_t assoc) {
        this->cache_name = cache_name;
        this->size       = size;
        this->blocksize  = blocksize;
        this->assoc      = assoc;

        this->initialise_member_vars();
        this->determine_addr_decode_strategy();
        this->construct_cache_topology();
        this->instantiate_prefetchers();
    }

    void data_request(std::string instruction) {
        this->decode_request(instruction);

        if (this->instr_mode == 'r') {
            this->read(this->instr_address, false);
        }
        else {
            this->write(this->instr_address, false);
        }
    }

};

void print_cache_contents(Generic_Cache *cache, const std::string& name) {
    std::cout << "===== " << name << " contents =====" << std::endl;
    
    for (uint32_t i = 0; i < cache->num_sets; i++) {
        std::vector<std::pair<uint32_t, std::pair<uint32_t, bool>>> valid_blocks;
        
        for (uint32_t j = 0; j < cache->assoc; j++) {
            if (cache->cache_sets[i][j].valid) {
                valid_blocks.push_back({cache->cache_sets[i][j].lru, 
                                       {cache->cache_sets[i][j].tag, cache->cache_sets[i][j].dirty}});
            }
        }
        
        if (!valid_blocks.empty()) {
            sort(valid_blocks.begin(), valid_blocks.end(), std::greater<std::pair<uint32_t, std::pair<uint32_t, bool>>>());
            
            std::cout << "set " << std::setw(6) << i << ":";
            for (auto& block : valid_blocks) {
                std::cout << "   " << std::hex << block.second.first << std::dec;
                if (block.second.second) std::cout << " D";
            }
            std::cout << std::endl;
        }
    }
    
    if (cache->pref_count > 0) {
        std::vector<std::pair<uint32_t, int>> valid_sbs;
        for (int i = 0; i < cache->pref_count; i++) {
            if (cache->pref_buffers[i].valid) {
                valid_sbs.push_back({cache->pref_buffers[i].lru, i});
            }
        }
        
        if (!valid_sbs.empty()) {
            std::cout << std::endl;
            std::cout << "===== Stream Buffer(s) contents =====" << std::endl;
            
            // Sort by LRU (most recent first)
            sort(valid_sbs.begin(), valid_sbs.end(), std::greater<std::pair<uint32_t, int>>());
            
            // Print each stream buffer on its own line
            for (auto& sb : valid_sbs) {
                int idx = sb.second;
                for (int j = 0; j < cache->pref_depth; j++) {
                    if (j > 0) std::cout << " ";
                    int pos = (cache->pref_buffers[idx].head + j) % cache->pref_depth;
                    std::cout << std::hex << cache->pref_buffers[idx].blocks[pos] << std::dec;
                }
                std::cout << std::endl;
            }
        }
    }
}

int main(int argc, char* argv[]) {
    std::fstream trace_file_handle;
    std::string line;
    uint32_t line_number;

    if (argc != 9) {
        std::cerr << "Usage: sim <BLOCKSIZE> <L1_SIZE> <L1_ASSOC> <L2_SIZE> <L2_ASSOC> <PREF_N> <PREF_M> <trace_file>" << std::endl;
        return 1;
    }
    
    uint32_t blocksize = std::stoul(argv[1]);
    uint32_t l1_size = std::stoul(argv[2]);
    uint32_t l1_assoc = std::stoul(argv[3]);
    uint32_t l2_size = std::stoul(argv[4]);
    uint32_t l2_assoc = std::stoul(argv[5]);
    int pref_n = std::stoi(argv[6]);
    int pref_m = std::stoi(argv[7]);
    std::string trace_file = argv[8];
    
    // Print configuration
    std::cout << "===== Simulator configuration =====" << std::endl;
    std::cout << "BLOCKSIZE:  " << blocksize << std::endl;
    std::cout << "L1_SIZE:    " << l1_size << std::endl;
    std::cout << "L1_ASSOC:   " << l1_assoc << std::endl;
    std::cout << "L2_SIZE:    " << l2_size << std::endl;
    std::cout << "L2_ASSOC:   " << l2_assoc << std::endl;
    std::cout << "PREF_N:     " << pref_n << std::endl;
    std::cout << "PREF_M:     " << pref_m << std::endl;
    std::cout << "trace_file: " << trace_file << std::endl;
    std::cout << std::endl;
    
    // Create caches
    Generic_Cache* l1 = new Generic_Cache("L1", l1_size, blocksize, l1_assoc);
    Generic_Cache* l2 = nullptr;
    
    if (l2_size > 0) {
        l2 = new Generic_Cache("L2", l2_size, blocksize, l2_assoc);
        l1->next_cache_level = l2;
    } else if (pref_n > 0) {
        l1->pref_count = pref_n;
        l1->pref_depth = pref_m;
        for (int i = 0; i < pref_n; i++) {
            l1->pref_buffers.push_back(stream_buffer_cell(pref_m));
        }
    }

    trace_file_handle.open(trace_file, std::ios::in);
    if (!trace_file_handle.is_open()) {
        std::cout << "Whoops, it's a good idea to check the file path" << std::endl;
        return 1;
    }

    while (std::getline(trace_file_handle, line)) {
        // printf("%d - %s\n", ++line_number, line.c_str());
        l1->data_request(line);
    }
    trace_file_handle.close();
    
    // Print cache contents
    print_cache_contents(l1, "L1");
    if (l2) {
        std::cout << std::endl;
        print_cache_contents(l2, "L2");
    }
    
    // Print measurements
    std::cout << std::endl;
    std::cout << "===== Measurements =====" << std::endl;
    std::cout << "a. L1 reads:                   " << l1->cache_reads << std::endl;
    std::cout << "b. L1 read misses:             " << l1->cache_read_misses << std::endl;
    std::cout << "c. L1 writes:                  " << l1->cache_writes << std::endl;
    std::cout << "d. L1 write misses:            " << l1->cache_write_misses << std::endl;
    std::cout << "e. L1 miss rate:               " << std::fixed << std::setprecision(4) 
         << (double)(l1->cache_read_misses + l1->cache_write_misses) / (l1->cache_reads + l1->cache_writes) << std::endl;
    std::cout << "f. L1 writebacks:              " << l1->cache_writebacks << std::endl;
    std::cout << "g. L1 prefetches:              " << l1->prefetches << std::endl;
    
    if (l2) {
        std::cout << "h. L2 reads (demand):          " << l2->demand_reads << std::endl;
        std::cout << "i. L2 read misses (demand):    " << l2->demand_read_misses << std::endl;
        std::cout << "j. L2 reads (prefetch):        " << l2->prefetch_reads << std::endl;
        std::cout << "k. L2 read misses (prefetch):  " << l2->prefetch_read_misses << std::endl;
        std::cout << "l. L2 writes:                  " << l2->cache_writes << std::endl;
        std::cout << "m. L2 write misses:            " << l2->cache_write_misses << std::endl;
        
        double l2_miss_rate = l2->demand_reads > 0 ? 
            (double)l2->demand_read_misses / l2->demand_reads : 0.0;
        std::cout << "n. L2 miss rate:               " << std::fixed << std::setprecision(4) << l2_miss_rate << std::endl;
        std::cout << "o. L2 writebacks:              " << l2->cache_writebacks << std::endl;
        std::cout << "p. L2 prefetches:              " << l2->prefetches << std::endl;
        
        uint64_t mem_traffic = l2->demand_read_misses + l2->prefetch_read_misses + 
                               l2->cache_write_misses + l2->cache_writebacks + l2->prefetches;
        std::cout << "q. memory traffic:             " << mem_traffic << std::endl;
    } else {
        std::cout << "h. L2 reads (demand):          0" << std::endl;
        std::cout << "i. L2 read misses (demand):    0" << std::endl;
        std::cout << "j. L2 reads (prefetch):        0" << std::endl;
        std::cout << "k. L2 read misses (prefetch):  0" << std::endl;
        std::cout << "l. L2 writes:                  0" << std::endl;
        std::cout << "m. L2 write misses:            0" << std::endl;
        std::cout << "n. L2 miss rate:               0.0000" << std::endl;
        std::cout << "o. L2 writebacks:              0" << std::endl;
        std::cout << "p. L2 prefetches:              0" << std::endl;
        
        uint64_t mem_traffic = l1->cache_read_misses + l1->cache_write_misses + l1->cache_writebacks + l1->prefetches;
        std::cout << "q. memory traffic:             " << mem_traffic << std::endl;
    }
    
    delete l1;
    delete l2;
    
    return 0;
}

