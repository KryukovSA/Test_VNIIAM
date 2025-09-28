#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <locale.h>

#define SYNC_MARKER 0x1ACFFC1D
#define SYNC_MARKER_LENGTH 32
#define INITIAL_BUFFER_SIZE 64

typedef struct {
    uint32_t* positions;
    int count;
    int capacity;
} MarkerList;

int get_bit(uint8_t byte, int bit_pos) {
    return (byte >> bit_pos) & 0x01;
}

void write_channels_to_csv(FILE* input, FILE* output) {
    uint8_t byte;
    while (fread(&byte, sizeof(uint8_t), 1, input) == 1) {
        int channel0 = get_bit(byte, 0);
        int channel1 = get_bit(byte, 1);
        fprintf(output, "%d,%d,%d\n", channel0, channel1, channel0 & channel1);
    }
}

void decode_data_stream(FILE* input, FILE* output) {
    uint8_t byte;
    int prev_ch0 = -1, prev_ch1 = -1;
    int samples_since_edge = 0;
    int bit_count = 0;
    int current_interval_length = 0;
    int mid_point = 0;
    int sync_detected = 0;

    while (fread(&byte, sizeof(uint8_t), 1, input) == 1) {
        int ch0 = get_bit(byte, 0);
        int ch1 = get_bit(byte, 1);

        if (prev_ch0 != -1 && (ch0 != prev_ch0 || ch1 != prev_ch1)) {
            if (sync_detected) {
                current_interval_length = samples_since_edge;
                mid_point = current_interval_length / 2;
            }
            samples_since_edge = 0;
            sync_detected = 1;
        }

        if (sync_detected && samples_since_edge == mid_point) {
            int decoded_bit = -1;
            if (ch0 == 0 && ch1 == 1) decoded_bit = 1;
            else if (ch0 == 1 && ch1 == 0) decoded_bit = 0;

            if (decoded_bit != -1) {
                fprintf(output, "%d\n", decoded_bit);
                bit_count++;
            }
        }

        samples_since_edge++;
        prev_ch0 = ch0;
        prev_ch1 = ch1;
    }
}

void init_marker_list(MarkerList* list) {
    list->positions = malloc(INITIAL_BUFFER_SIZE * sizeof(uint32_t));
    list->count = 0;
    list->capacity = INITIAL_BUFFER_SIZE;
}

void add_marker(MarkerList* list, uint32_t position) {
    if (list->count >= list->capacity) {
        list->capacity *= 2;
        list->positions = realloc(list->positions, list->capacity * sizeof(uint32_t));
    }
    list->positions[list->count++] = position;
}

void free_marker_list(MarkerList* list) {
    free(list->positions);
    list->positions = NULL;
    list->count = list->capacity = 0;
}

void find_all_markers(FILE* input, MarkerList* markers) {
    char line[8];
    uint32_t shift_reg = 0;
    uint32_t bit_count = 0;

    rewind(input);
    while (fgets(line, sizeof(line), input)) {
        int bit = atoi(line);
        shift_reg = (shift_reg << 1) | (bit & 1);
        bit_count++;

        if (bit_count >= 32) {
            uint32_t window = shift_reg & 0xFFFFFFFF;
            if (window == SYNC_MARKER || (~window & 0xFFFFFFFF) == SYNC_MARKER) {
                add_marker(markers, bit_count - 32);
            }
        }
    }
}

void process_telemetry_frames(FILE* input, FILE* output) {
    MarkerList markers;
    char line[8];
    init_marker_list(&markers);

    find_all_markers(input, &markers);

    if (markers.count < 2) {
        printf("Не найдено достаточное количество маркеров (требуется минимум 2)\n");
        free_marker_list(&markers);
        return;
    }

    int min_frame_size = INT_MAX;
    int max_frame_size = 0;
    int total_valid_frames = 0;

    for (int i = 1; i < markers.count; i++) {
        int frame_size = markers.positions[i] - markers.positions[i - 1];
        if (frame_size > 0) {
            if (frame_size < min_frame_size) min_frame_size = frame_size;
            if (frame_size > max_frame_size) max_frame_size = frame_size;
            total_valid_frames++;
        }
    }

    printf("Обнаружено %d кадров:\n", total_valid_frames);
    printf("Минимальный размер: %d бит\n", min_frame_size);
    printf("Максимальный размер: %d бит\n", max_frame_size);

    int max_words_needed = (max_frame_size + 7) / 8;
    uint8_t* frame_data = malloc(max_words_needed);
    if (!frame_data) {
        printf("Ошибка выделения памяти\n");
        free_marker_list(&markers);
        return;
    }

    rewind(input);
    uint32_t bit_count = 0;
    int current_marker = 0;
    int frames_written = 0;

    while (fgets(line, sizeof(line), input) && current_marker < markers.count - 1) {
        int bit = atoi(line);

        if (bit_count == markers.positions[current_marker]) {
            memset(frame_data, 0, max_words_needed);
        }

        if (bit_count >= markers.positions[current_marker] &&
            bit_count < markers.positions[current_marker + 1]) {

            int pos_in_frame = bit_count - markers.positions[current_marker];
            int word_pos = pos_in_frame / 8;
            int bit_pos = 7 - (pos_in_frame % 8);

            if (word_pos < max_words_needed) {
                frame_data[word_pos] |= (bit & 1) << bit_pos;
            }

            // Конец кадра
            if (bit_count == markers.positions[current_marker + 1] - 1) {
                int frame_size = markers.positions[current_marker + 1] - markers.positions[current_marker];
                int bytes_to_write = (frame_size + 7) / 8;

                if (fwrite(frame_data, 1, bytes_to_write, output) != bytes_to_write) {
                    printf("Ошибка записи кадра %d\n", frames_written);
                    break;
                }
                frames_written++;

                printf("Записан кадр %d: %d бит (%d слов)\n",
                    frames_written, frame_size, bytes_to_write);

                current_marker++;
            }
        }

        bit_count++;
    }

    free(frame_data);
    free_marker_list(&markers);
    printf("Обработка завершена. Записано %d кадров.\n", frames_written);
}

int main() {
    setlocale(LC_ALL, "ru_RU.CP1251");
    FILE* input = fopen("../../udk_dump.bin", "rb");
    if (!input) {
        perror("Failed to open input file");
        return 1;
    }

    FILE* csv = fopen("channels.csv", "w");
    if (!csv) {
        perror("Failed to create channels.csv");
        fclose(input);
        return 1;
    }
    write_channels_to_csv(input, csv);
    fclose(csv);

    rewind(input);
    FILE* decoded = fopen("decoded.csv", "w");
    if (!decoded) {
        perror("Failed to create decoded.csv");
        fclose(input);
        return 1;
    }
    decode_data_stream(input, decoded);
    fclose(decoded);
    fclose(input);

    FILE* decoded_input = fopen("decoded.csv", "r");
    if (!decoded_input) {
        perror("Failed to open decoded.csv");
        return 1;
    }

    FILE* output = fopen("out.bin", "wb");
    if (!output) {
        perror("Failed to create out.bin");
        fclose(decoded_input);
        return 1;
    }

    process_telemetry_frames(decoded_input, output);

    fclose(decoded_input);
    fclose(output);

    printf("Processing completed successfully\n");
    return 0;
}
