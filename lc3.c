#include "stdio.h"
#include "stdint.h"
#include "signal.h"
/* windows only */
#include "Windows.h"
#include "conio.h"  // _kbhit

void restore_input_buffering(void);
uint16_t swap16(uint16_t);
int read_image(const char*);
void handle_interrupt(int);
void mem_write(uint16_t, uint16_t);
uint16_t mem_read(uint16_t);
void disable_input_buffering(void);
uint16_t check_key(void);
#pragma region Hardware

// memory
#define MEMORY_MAX (1 << 16) /* 128 kb */
uint16_t memory[MEMORY_MAX];
HANDLE hStdin = INVALID_HANDLE_VALUE;
DWORD fdwMode, fdwOldMode;


// registers
enum {
    R_R0 = 0,
    R_R1,
    R_R2,
    R_R3,
    R_R4,
    R_R5,
    R_R6,
    R_R7,
    R_PC, /* program counter: addr of next instr */
    R_COND,
    R_COUNT /* count of registers */
};
uint16_t reg[R_COUNT];

// op codes
enum {
    OP_BR = 0,
    OP_ADD,
    OP_LD,
    OP_ST,
    OP_JSR,
    OP_AND,
    OP_LDR,
    OP_STR,
    OP_RTI,
    OP_NOT,
    OP_LDI,
    OP_STI,
    OP_JMP,
    OP_RES,
    OP_LEA,
    OP_TRAP
};

// condition flags
enum {
    FL_POS = 1 << 0,
    FL_ZRO = 1 << 1,
    FL_NEG = 1 << 2
};
#pragma endregion

// TRAP codes
enum
{
    TRAP_GETC = 0x20,  /* get character from keyboard, not echoed onto the terminal */
    TRAP_OUT = 0x21,   /* output a character */
    TRAP_PUTS = 0x22,  /* output a word string */
    TRAP_IN = 0x23,    /* get character from keyboard, echoed onto the terminal */
    TRAP_PUTSP = 0x24, /* output a byte string */
    TRAP_HALT = 0x25   /* halt the program */
};

enum
{
    MR_KBSR = 0xFE00, /* keyboard status */
    MR_KBDR = 0xFE02  /* keyboard data */
};

#define DR(instr) (((instr) >> 9) & 0x7)
#define SR1(instr) (((instr) >> 6) & 0x7)
#define SR2(instr) ((instr) & 0x7)
#define PCoffset9(instr) (sign_extend((instr) & 0x1FF, 9))

#pragma region Helpers
void handle_interrupt(int signal)
{
    restore_input_buffering();
    printf("\n");
    exit(-2);
}
void read_image_file(FILE* file)
{
    /* the origin tells us where in memory to place the image */
    uint16_t origin;
    fread(&origin, sizeof(origin), 1, file);
    origin = swap16(origin);

    /* we know the maximum file size so we only need one fread */
    uint16_t max_read = MEMORY_MAX - origin;
    uint16_t* p = memory + origin;
    size_t read = fread(p, sizeof(uint16_t), max_read, file);

    /* swap to little endian */
    while (read-- > 0)
    {
        *p = swap16(*p);
        ++p;
    }
}
uint16_t swap16(uint16_t x)
{
    return (x << 8) | (x >> 8);
}
int read_image(const char* image_path)
{
    FILE* file = fopen(image_path, "rb");
    if (!file) { return 0; };
    read_image_file(file);
    fclose(file);
    return 1;
}
void mem_write(uint16_t address, uint16_t val)
{
    memory[address] = val;
}

uint16_t mem_read(uint16_t address)
{
    if (address == MR_KBSR)
    {
        if (check_key())
        {
            memory[MR_KBSR] = (1 << 15);
            memory[MR_KBDR] = getchar();
        }
        else
        {
            memory[MR_KBSR] = 0;
        }
    }
    return memory[address];
}


void disable_input_buffering()
{
    hStdin = GetStdHandle(STD_INPUT_HANDLE);
    GetConsoleMode(hStdin, &fdwOldMode); /* save old mode */
    fdwMode = fdwOldMode
            ^ ENABLE_ECHO_INPUT  /* no input echo */
            ^ ENABLE_LINE_INPUT; /* return when one or
                                    more characters are available */
    SetConsoleMode(hStdin, fdwMode); /* set new mode */
    FlushConsoleInputBuffer(hStdin); /* clear buffer */
}

void restore_input_buffering()
{
    SetConsoleMode(hStdin, fdwOldMode);
}

uint16_t check_key()
{
    return WaitForSingleObject(hStdin, 1000) == WAIT_OBJECT_0 && _kbhit();
}
// fills in 1s for negative numbers
uint16_t sign_extend(uint16_t x, int bit_count) {
    /*  visual
        00001011 (11), 5
        1. shift 4 bits right
            0000
        &   0001
        =   0000 => return x;

        case true: say x = 00111011
        0xFFFF = 1111111111111111
        << 4 =   11111111111111110000

                            00111011
            |  111111111111111100000
            =  111111111111111111011
    */
    if ((x >> (bit_count - 1)) & 1) { /* if x shifted right by bit_count - 1 has a 1 @ bit 0 place*/
        x |= (0xFFFF << bit_count);
    }
    return x;
}

void update_flags(uint16_t r) {
    if (reg[r] == 0) {
        reg[R_COND] = FL_ZRO;
    } else if (reg[r] >> 15) { /* negative */
        reg[R_COND] = FL_NEG;
    } else {
        reg[R_COND] = FL_POS;
    }
}
#pragma endregion

int main(int argc, const char* argv[]) {

    
    #pragma region Load Args

    if (argc < 2) {
        printf("lcs [image-file1] ... \n");
        exit(2);
    }

    for (int i = 1; i < argc; ++i) {
        if (!read_image(argv[i])) {
            printf("failed to load image: %s\n", argv[i]);
            exit(1);
        }
    }
    #pragma endregion

    signal(SIGINT, handle_interrupt);
    disable_input_buffering();

    reg[R_COND] = FL_ZRO;

    // set PC to start, 0x3000 is default
    #define PC_START 0x3000
    reg[R_PC] = PC_START;

    bool running = true;
    while (running) {

        uint16_t instr = mem_read(reg[R_PC]++);
        uint16_t op = instr >> 12;
        uint16_t r0, r1, offset, imm_flag;
        uint16_t* cp;


        switch (op) {
            case OP_ADD:
                /* destination register */
                /* visual
                    111010101101011
                        ^^^    (instr)
                         DR
                    1110101 (shift 9 bits)
                    101 (& 0x7)
                    1. shift all bits 9 to the right
                    2. use "& 0x7" to perform bitwise AND (only 1 & 1 = 1)
                */
                r0 = DR(instr);
                /* first operand */
                r1 = SR1(instr);
                /* imm5 or not */
                imm_flag = (instr >> 5) & 0x1;

                if (imm_flag) {
                    /* second operand is embedded in the instr */
                    /*
                        111010101101011
                        &      00011111
                        =      00001011
                    */
                    uint16_t imm5 = sign_extend(instr & 0x1F, 5); /* 0x1F = 00011111 */
                    reg[r0] = reg[r1] + imm5;
                } else {
                    /* second operand is found in register */
                    uint16_t r2 = SR2(instr);
                    reg[r0] = reg[r1] + reg[r2];
                }
                update_flags(r0);
                break;
            case OP_AND:
                r0 = DR(instr);
                r1 = SR1(instr);
                imm_flag = (instr >> 5) & 0x1;

                if (imm_flag) {
                    uint16_t imm5 = sign_extend(instr & 0x1F, 5);
                    reg[r0] = reg[r1] & imm5;
                } else {
                    uint16_t r2 = SR2(instr);
                    reg[r0] = reg[r1] & reg[r2];
                }
                break;
            case OP_NOT:
                r0 = DR(instr);
                r1 = SR1(instr);
                reg[r0] = ~reg[r1];
                update_flags(r0);
                break;
            case OP_BR:
                /* PCoffset9 with 0001 1111 1111 (two-complement extra bit) */
                offset = PCoffset9(instr);
                uint16_t cond_flag = (instr >> 9) & 0x7; /* conditions n,z,p are 9-11 */

                /* condition flag is 1 || 0 for bits at nzp, if any are true, go to branch from offset */
                if (cond_flag & reg[R_COND]) {
                    reg[R_PC] += offset;
                }
                
                break;
            case OP_JMP:
                r1 = (instr >> 6) & 0x7;
                
                reg[R_PC] = reg[r1];
                break;
            case OP_JSR:
                reg[R_R7] = reg[R_PC];
                uint16_t flag = (instr >> 11) & 1;

                if (!flag) {
                    r1 = (instr >> 6) & 0x7;
                    reg[R_PC] = reg[r1];
                } else {
                    offset = sign_extend(instr & 0x7FF, 11);
                    reg[R_PC] += offset;
                }
                break;
            case OP_LD:
                r0 = DR(instr);
                offset = PCoffset9(instr);

                reg[r0] = mem_read(reg[R_PC] + offset);
                update_flags(r0);

                break;
            case OP_LDI:
                r0 = DR(instr);
                offset = PCoffset9(instr);

                reg[r0] = mem_read(mem_read(reg[R_PC] + offset));
                update_flags(r0);
                break;
            case OP_LDR:
                r0 = DR(instr);
                r1 = (instr >> 6) & 0x7;
                offset = sign_extend(instr & 0x3F, 6);
                reg[r0] = mem_read(reg[r1] + offset);
                update_flags(r0);
                break;
            case OP_LEA:
                r0 = DR(instr);
                offset = PCoffset9(instr);
                reg[r0] = reg[R_PC] + offset;
                update_flags(r0);
                break;
            case OP_ST:
                offset = PCoffset9(instr);
                r0 = (instr >> 9) & 0x7;
                mem_write(reg[R_PC] + offset, reg[r0]);  
                break;
            case OP_STI:
                offset = PCoffset9(instr);
                r0 = (instr >> 9) & 0x7;
                mem_write(mem_read(reg[R_PC] + offset), reg[r0]);
                break;
            case OP_STR:
                r0 = (instr >> 9) & 0x7;
                r1 = (instr >> 6) & 0x7;
                offset = sign_extend(instr & 0x3F, 6);
                mem_write(reg[r1] + offset, r0);
                break;
            case OP_TRAP:
                reg[R_R7] = reg[R_PC];

                switch (instr & 0xFF) {
                    case TRAP_GETC:
                        reg[R_R0] = (uint16_t)getchar();
                        update_flags(R_R0);
                        break;
                    case TRAP_OUT:
                        putc((char)reg[R_R0], stdout);
                        fflush(stdout);
                        break;
                    case TRAP_PUTS:
                        cp = memory + reg[R_R0];
                        while (*cp) {
                            putc((char)*cp, stdout);
                            ++cp;
                        }
                        fflush(stdout);
                        break;
                    case TRAP_IN:
                        printf("Enter a character: ");
                        char c = getchar();
                        putc(c, stdout);
                        fflush(stdout);
                        reg[R_R0] = (uint16_t)c;
                        update_flags(R_R0);
                        break;
                    case TRAP_PUTSP:
                        cp = memory + reg[R_R0];
                        while (*cp) {
                            char char1 = (*cp) & 0xFF;
                            putc(char1, stdout);
                            char char2 = (*cp) >> 8;
                            if (char2)
                                putc(char2, stdout);
                            ++cp;
                        }
                        fflush(stdout);
                        break;
                    case TRAP_HALT:
                        puts("HALT");
                        fflush(stdout);
                        running = false;
                        break;
                }
                break;
            case OP_RES:
            case OP_RTI:
            default:
                abort();
                break;
            
        }
    }
    restore_input_buffering();

}
