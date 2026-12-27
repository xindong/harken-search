#include "whisper_macos.h"
#import <Foundation/Foundation.h>
#include <CommonCrypto/CommonDigest.h>

namespace {
// Official LFS objects at the immutable revision used below.
const char* ModelDigest(const std::string& name) {
    if (name == "tiny") return "be07e048e1e599ad46341c8d2a135645097a538221678b7acdd1b1919c6e1b21";
    if (name == "base") return "60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe";
    if (name == "small") return "1be3a9b2063867b937e64e2ec7483364a79917e157fa98c5d94b5c1fffea987b";
    if (name == "medium") return "6c14d5adee5f86394037b4e4e8b59f1673b6cee10e3cf0b11bbdbee79c156208";
    return nullptr;
}

bool VerifyModel(NSURL* file, const char* expected, const std::atomic<bool>& stopping) {
    NSInputStream* stream = [NSInputStream inputStreamWithURL:file];
    [stream open];
    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
    uint8_t buffer[65536];
    NSInteger count = 0;
    while (!stopping && (count = [stream read:buffer maxLength:sizeof(buffer)]) > 0)
        CC_SHA256_Update(&ctx, buffer, static_cast<CC_LONG>(count));
    [stream close];
    if (count < 0 || stopping) return false;
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256_Final(digest, &ctx);
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < sizeof(digest); ++i) {
        if (hex[digest[i] >> 4] != expected[2*i] || hex[digest[i] & 15] != expected[2*i+1])
            return false;
    }
    return true;
}
}

std::string Platform::CreateWhisperOutputDirectory(const std::string& root) {
    @autoreleasepool {
        NSString* parent = [NSString stringWithUTF8String:root.c_str()];
        if (!parent.length) return {};
        // Reserve a new directory atomically. Never reuse a previous task's output,
        // even across launches or when two sources differ only by extension.
        NSString* folder = [parent stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
        if (![NSFileManager.defaultManager createDirectoryAtPath:folder
                withIntermediateDirectories:NO attributes:nil error:nullptr]) return {};
        return folder.fileSystemRepresentation;
    }
}

std::string Platform::SimplifyWhisperTranscript(const std::string& text) {
    @autoreleasepool {
        NSString* source = [NSString stringWithUTF8String:text.c_str()];
        NSString* result = [source stringByApplyingTransform:@"Traditional-Simplified" reverse:NO];
        return result ? std::string(result.UTF8String) : text;
    }
}

bool Platform::DownloadWhisperModel(const std::string& name, const std::string& path,
                                    const std::atomic<bool>& stopping,
                                    const std::function<void(float)>& progress) {
    @autoreleasepool {
        const char* expected = ModelDigest(name);
        NSString* destination = [NSString stringWithUTF8String:path.c_str()];
        if (!expected || !destination.length || stopping) return false;
        NSString* address = [NSString stringWithFormat:
            @"https://huggingface.co/ggerganov/whisper.cpp/resolve/"
             "5359861c739e955e79d9a303bcbc70fb988958b1/ggml-%s.bin", name.c_str()];
        NSURLSessionConfiguration* config = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        config.timeoutIntervalForRequest = 60;
        config.timeoutIntervalForResource = 3600;
        NSURLSession* session = [NSURLSession sessionWithConfiguration:config];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        __block bool saved = false;
        NSURLSessionDownloadTask* task = [session downloadTaskWithURL:[NSURL URLWithString:address]
            completionHandler:^(NSURL* file, NSURLResponse* response, NSError* error) {
                // NSURLSession owns the partial file. Never overwrite an existing local model.
                if (!error && file && [response isKindOfClass:[NSHTTPURLResponse class]] &&
                    ((NSHTTPURLResponse*)response).statusCode == 200 &&
                    VerifyModel(file, expected, stopping)) {
                    saved = [[NSFileManager defaultManager] moveItemAtURL:file
                        toURL:[NSURL fileURLWithPath:destination] error:nullptr];
                }
                dispatch_semaphore_signal(done);
            }];
        [task resume];
        while (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 200*NSEC_PER_MSEC))) {
            if (stopping) {
                [task cancel];
                dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
                break;
            }
            const int64_t total = task.countOfBytesExpectedToReceive;
            if (progress && total > 0) progress(static_cast<float>(task.countOfBytesReceived) / total);
        }
        [session finishTasksAndInvalidate];
        if (progress && saved) progress(1.f);
        return saved;
    }
}
