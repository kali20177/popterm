#include "platform/HttpClient.h"

#import <Foundation/Foundation.h>

#include <dispatch/dispatch.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace pt {
namespace {

bool schemeIsHttps(std::string_view url) {
    constexpr std::string_view kHttps = "https://";
    if (url.size() < kHttps.size()) return false;
    for (std::size_t i = 0; i < kHttps.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(url[i]);
        const unsigned char expected =
            static_cast<unsigned char>(kHttps[i]);
        if (std::tolower(c) != expected) return false;
    }
    return true;
}

NSString* toNSString(std::string_view text) {
    if (text.empty()) return @"";
    NSString* value = [[NSString alloc] initWithBytes:text.data()
                                              length:text.size()
                                            encoding:NSUTF8StringEncoding];
    return value ? [value autorelease] : @"";
}

std::string fromNSString(NSString* text) {
    if (text == nil) return {};
    const char* utf8 = [text UTF8String];
    return utf8 ? std::string(utf8) : std::string();
}

NSURLSessionConfiguration* makeConfiguration() {
    NSURLSessionConfiguration* config =
        [NSURLSessionConfiguration ephemeralSessionConfiguration];
    config.HTTPShouldSetCookies = NO;
    config.HTTPCookieAcceptPolicy = NSHTTPCookieAcceptPolicyNever;
    config.URLCache = nil;
    config.requestCachePolicy = NSURLRequestReloadIgnoringLocalAndRemoteCacheData;
    return config;
}

NSMutableURLRequest* makeRequest(NSURL* url, int timeoutMs) {
    NSMutableURLRequest* request =
        [NSMutableURLRequest requestWithURL:url
                                cachePolicy:NSURLRequestReloadIgnoringLocalAndRemoteCacheData
                            timeoutInterval:std::max(timeoutMs, 1) / 1000.0];
    [request setHTTPMethod:@"GET"];
    return request;
}

// Rejects redirects that leave https when the original request was https.
// The transport accepts http:// only for loopback contract tests.
@interface PoptermRedirectGuard : NSObject <NSURLSessionTaskDelegate> {
@public
    BOOL requireHttps;
}
@end

@implementation PoptermRedirectGuard
- (void)URLSession:(NSURLSession*)session
                          task:(NSURLSessionTask*)task
    willPerformHTTPRedirection:(NSHTTPURLResponse*)response
                    newRequest:(NSURLRequest*)request
             completionHandler:(void (^)(NSURLRequest*))completionHandler {
    (void)session;
    (void)task;
    (void)response;
    NSString* scheme = request.URL.scheme.lowercaseString;
    if (requireHttps && ![scheme isEqualToString:@"https"]) {
        completionHandler(nil);
        return;
    }
    completionHandler(request);
}
@end

@interface PoptermDownloadDelegate : NSObject <NSURLSessionDownloadDelegate> {
@public
    long long maxBytes;
    BOOL requireHttps;
    BOOL cancelled;
    BOOL limitExceeded;
    BOOL finished;
    NSError* failure;
    NSURL* destination;
    NSString* destinationPath;
    dispatch_semaphore_t semaphore;
    std::function<bool(long long, long long)>* progress;
}
@end

@implementation PoptermDownloadDelegate
- (void)dealloc {
    [failure release];
    [destination release];
    [destinationPath release];
    [super dealloc];
}

- (void)URLSession:(NSURLSession*)session
                 downloadTask:(NSURLSessionDownloadTask*)downloadTask
    didWriteData:(int64_t)bytesWritten
    totalBytesWritten:(int64_t)totalBytesWritten
    totalBytesExpectedToWrite:(int64_t)totalBytesExpectedToWrite {
    (void)session;
    (void)bytesWritten;
    if (totalBytesWritten > maxBytes) {
        limitExceeded = YES;
        [downloadTask cancel];
        return;
    }
    if (progress && *progress) {
        const long long total =
            totalBytesExpectedToWrite > 0 ? totalBytesExpectedToWrite : 0;
        if (!(*progress)(totalBytesWritten, total)) {
            cancelled = YES;
            [downloadTask cancel];
        }
    }
}

- (void)URLSession:(NSURLSession*)session
                 downloadTask:(NSURLSessionDownloadTask*)downloadTask
    didFinishDownloadingToURL:(NSURL*)location {
    (void)session;
    NSURLResponse* response = downloadTask.response;
    if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
        const NSInteger status = ((NSHTTPURLResponse*)response).statusCode;
        if (status < 200 || status >= 300) {
            failure = [[NSError
                errorWithDomain:@"popterm.http"
                           code:status
                       userInfo:@{
                           NSLocalizedDescriptionKey :
                               [NSString stringWithFormat:@"HTTP %ld",
                                                          (long)status]
                       }] retain];
            return;
        }
    }
    if (destinationPath.length == 0) return;
    NSURL* dest = [NSURL fileURLWithPath:destinationPath];
    NSFileManager* manager = [NSFileManager defaultManager];
    [manager removeItemAtURL:dest error:nil];
    NSError* moveError = nil;
    if (![manager copyItemAtURL:location toURL:dest error:&moveError]) {
        failure = [moveError retain];
    } else {
        destination = [dest retain];
    }
}

- (void)URLSession:(NSURLSession*)session
                    task:(NSURLSessionTask*)task
    didCompleteWithError:(NSError*)error {
    (void)session;
    (void)task;
    if (error != nil && failure == nil) {
        failure = [error retain];
    }
    if (!finished) {
        finished = YES;
        dispatch_semaphore_signal(semaphore);
    }
}

- (void)URLSession:(NSURLSession*)session
                          task:(NSURLSessionTask*)task
    willPerformHTTPRedirection:(NSHTTPURLResponse*)response
                    newRequest:(NSURLRequest*)request
             completionHandler:(void (^)(NSURLRequest*))completionHandler {
    (void)session;
    (void)task;
    (void)response;
    NSString* scheme = request.URL.scheme.lowercaseString;
    if (requireHttps && ![scheme isEqualToString:@"https"]) {
        completionHandler(nil);
        return;
    }
    completionHandler(request);
}
@end

class MacHttpClient final : public HttpClient {
public:
    Result<std::string> get(std::string_view url, std::size_t maxBytes,
                            int timeoutMs) override {
        @autoreleasepool {
            NSURL* nsUrl = [NSURL URLWithString:toNSString(url)];
            if (nsUrl == nil) return fail("invalid URL");
            NSMutableURLRequest* request = makeRequest(nsUrl, timeoutMs);
            NSURLSessionConfiguration* config = makeConfiguration();
            PoptermRedirectGuard* guard =
                [[PoptermRedirectGuard alloc] init];
            guard->requireHttps = schemeIsHttps(url);
            NSURLSession* session =
                [NSURLSession sessionWithConfiguration:config
                                              delegate:guard
                                         delegateQueue:nil];

            __block NSData* data = nil;
            __block NSURLResponse* response = nil;
            __block NSError* error = nil;
            dispatch_semaphore_t semaphore = dispatch_semaphore_create(0);
            NSURLSessionDataTask* task = [session
                dataTaskWithRequest:request
                  completionHandler:^(NSData* receivedData,
                                      NSURLResponse* receivedResponse,
                                      NSError* receivedError) {
                    data = [receivedData retain];
                    response = [receivedResponse retain];
                    error = [receivedError retain];
                    dispatch_semaphore_signal(semaphore);
                  }];
            [task resume];
            dispatch_semaphore_wait(semaphore, DISPATCH_TIME_FOREVER);
            [session finishTasksAndInvalidate];
            dispatch_release(semaphore);
            [guard release];

            Result<std::string> result;
            if (error != nil) {
                result = fail(fromNSString(error.localizedDescription));
            } else if (![response isKindOfClass:[NSHTTPURLResponse class]]) {
                result = fail("missing HTTP response");
            } else {
                const NSInteger status =
                    ((NSHTTPURLResponse*)response).statusCode;
                if (status < 200 || status >= 300) {
                    result = fail("HTTP " + std::to_string(status));
                } else if (data.length > maxBytes) {
                    result = fail("response exceeds size limit");
                } else {
                    std::string body;
                    if (data.length > 0) {
                        body.assign(static_cast<const char*>(data.bytes),
                                    data.length);
                    }
                    result = std::move(body);
                }
            }
            [data release];
            [response release];
            [error release];
            return result;
        }
    }

    Result<void> download(
        std::string_view url, const std::string& destPath, long long maxBytes,
        int timeoutMs,
        std::function<bool(long long, long long)> onProgress) override {
        @autoreleasepool {
            NSURL* nsUrl = [NSURL URLWithString:toNSString(url)];
            if (nsUrl == nil) return fail("invalid URL");
            NSMutableURLRequest* request = makeRequest(nsUrl, timeoutMs);
            NSURLSessionConfiguration* config = makeConfiguration();
            PoptermDownloadDelegate* delegate =
                [[PoptermDownloadDelegate alloc] init];
            delegate->maxBytes = std::max<long long>(maxBytes, 0);
            delegate->requireHttps = schemeIsHttps(url);
            delegate->destinationPath = [toNSString(destPath) retain];
            delegate->progress = &onProgress;
            dispatch_semaphore_t semaphore = dispatch_semaphore_create(0);
            delegate->semaphore = semaphore;

            NSOperationQueue* queue = [[NSOperationQueue alloc] init];
            queue.maxConcurrentOperationCount = 1;
            NSURLSession* session =
                [NSURLSession sessionWithConfiguration:config
                                              delegate:delegate
                                         delegateQueue:queue];
            NSURLSessionDownloadTask* task =
                [session downloadTaskWithRequest:request];
            [task resume];
            dispatch_semaphore_wait(semaphore, DISPATCH_TIME_FOREVER);
            [session finishTasksAndInvalidate];
            [queue release];

            Result<void> result;
            if (delegate->limitExceeded) {
                result = fail("response exceeds size limit");
            } else if (delegate->cancelled) {
                result = fail("download cancelled");
            } else if (delegate->failure != nil) {
                result = fail(
                    fromNSString(delegate->failure.localizedDescription));
            } else if (delegate->destination == nil) {
                result = fail("download did not complete");
            } else {
                result = {};
            }
            if (!result) {
                std::error_code ec;
                std::filesystem::remove(destPath, ec);
            }
            dispatch_release(semaphore);
            [delegate release];
            return result;
        }
    }
};

}  // namespace

std::unique_ptr<HttpClient> createHttpClient() {
    return std::make_unique<MacHttpClient>();
}

}  // namespace pt
