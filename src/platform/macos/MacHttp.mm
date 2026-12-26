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

#include "core/HttpUrl.h"

namespace pt {
namespace {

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

constexpr NSUInteger kMaxRedirects = 5;

// Streaming manifest fetch: enforces the byte cap as data arrives and rejects
// redirects that leave https when the original request was https.
@interface PoptermDataDelegate : NSObject <NSURLSessionDataDelegate> {
@public
    BOOL requireHttps;
    NSUInteger maxBytes;
    NSUInteger redirectCount;
    BOOL tooManyRedirects;
    BOOL limitExceeded;
    BOOL finished;
    NSMutableData* data;
    NSURLResponse* response;
    NSError* failure;
    dispatch_semaphore_t semaphore;
}
@end

@implementation PoptermDataDelegate
- (void)dealloc {
    [data release];
    [response release];
    [failure release];
    [super dealloc];
}

- (void)URLSession:(NSURLSession*)session
                dataTask:(NSURLSessionDataTask*)dataTask
      didReceiveResponse:(NSURLResponse*)receivedResponse
       completionHandler:
           (void (^)(NSURLSessionResponseDisposition))completionHandler {
    (void)session;
    response = [receivedResponse retain];
    if ([receivedResponse isKindOfClass:[NSHTTPURLResponse class]]) {
        const long long expected =
            ((NSHTTPURLResponse*)receivedResponse).expectedContentLength;
        if (expected > static_cast<long long>(maxBytes)) {
            limitExceeded = YES;
            [dataTask cancel];
        }
    }
    completionHandler(NSURLSessionResponseAllow);
}

- (void)URLSession:(NSURLSession*)session
          dataTask:(NSURLSessionDataTask*)dataTask
    didReceiveData:(NSData*)receivedData {
    (void)session;
    (void)dataTask;
    if (data == nil) data = [[NSMutableData alloc] init];
    if (data.length + receivedData.length > maxBytes) {
        limitExceeded = YES;
        [dataTask cancel];
        return;
    }
    [data appendData:receivedData];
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
    willPerformHTTPRedirection:(NSHTTPURLResponse*)redirectResponse
                    newRequest:(NSURLRequest*)request
             completionHandler:(void (^)(NSURLRequest*))completionHandler {
    (void)session;
    (void)task;
    (void)redirectResponse;
    NSString* scheme = request.URL.scheme.lowercaseString;
    if (requireHttps && ![scheme isEqualToString:@"https"]) {
        completionHandler(nil);
        return;
    }
    if (redirectCount >= kMaxRedirects) {
        tooManyRedirects = YES;
        completionHandler(nil);
        return;
    }
    ++redirectCount;
    completionHandler(request);
}
@end

@interface PoptermDownloadDelegate : NSObject <NSURLSessionDownloadDelegate> {
@public
    long long maxBytes;
    BOOL requireHttps;
    NSUInteger redirectCount;
    BOOL tooManyRedirects;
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
    NSURLResponse* taskResponse = downloadTask.response;
    if ([taskResponse isKindOfClass:[NSHTTPURLResponse class]]) {
        const NSInteger status =
            ((NSHTTPURLResponse*)taskResponse).statusCode;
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
    willPerformHTTPRedirection:(NSHTTPURLResponse*)redirectResponse
                    newRequest:(NSURLRequest*)request
             completionHandler:(void (^)(NSURLRequest*))completionHandler {
    (void)session;
    (void)task;
    (void)redirectResponse;
    NSString* scheme = request.URL.scheme.lowercaseString;
    if (requireHttps && ![scheme isEqualToString:@"https"]) {
        completionHandler(nil);
        return;
    }
    if (redirectCount >= kMaxRedirects) {
        tooManyRedirects = YES;
        completionHandler(nil);
        return;
    }
    ++redirectCount;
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
            config.timeoutIntervalForResource =
                std::max(timeoutMs, 1) / 1000.0;
            PoptermDataDelegate* delegate =
                [[PoptermDataDelegate alloc] init];
            delegate->requireHttps = isHttpsUrl(url);
            delegate->maxBytes = maxBytes;
            dispatch_semaphore_t semaphore = dispatch_semaphore_create(0);
            delegate->semaphore = semaphore;
            NSURLSession* session =
                [NSURLSession sessionWithConfiguration:config
                                              delegate:delegate
                                         delegateQueue:nil];
            NSURLSessionDataTask* task =
                [session dataTaskWithRequest:request];
            [task resume];
            dispatch_semaphore_wait(semaphore, DISPATCH_TIME_FOREVER);
            [session finishTasksAndInvalidate];

            Result<std::string> result;
            if (delegate->tooManyRedirects) {
                result = fail("too many redirects");
            } else if (delegate->limitExceeded) {
                result = fail("response exceeds size limit");
            } else if (delegate->failure != nil) {
                result =
                    fail(fromNSString(delegate->failure.localizedDescription));
            } else if (![delegate->response
                           isKindOfClass:[NSHTTPURLResponse class]]) {
                result = fail("missing HTTP response");
            } else {
                const NSInteger status =
                    ((NSHTTPURLResponse*)delegate->response).statusCode;
                if (status < 200 || status >= 300) {
                    result = fail("HTTP " + std::to_string(status));
                } else if (delegate->data.length > maxBytes) {
                    result = fail("response exceeds size limit");
                } else {
                    std::string body;
                    if (delegate->data.length > 0) {
                        body.assign(
                            static_cast<const char*>(delegate->data.bytes),
                            delegate->data.length);
                    }
                    result = std::move(body);
                }
            }
            dispatch_release(semaphore);
            [delegate release];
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
            config.timeoutIntervalForResource =
                std::max(timeoutMs, 1) / 1000.0;
            PoptermDownloadDelegate* delegate =
                [[PoptermDownloadDelegate alloc] init];
            delegate->maxBytes = std::max<long long>(maxBytes, 0);
            delegate->requireHttps = isHttpsUrl(url);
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
            if (delegate->tooManyRedirects) {
                result = fail("too many redirects");
            } else if (delegate->limitExceeded) {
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
