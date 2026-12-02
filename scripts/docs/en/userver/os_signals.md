# Handling OS signals

## Default behavior

- `SIGINT` - return trace
- `SIGTERM`, `SIGQUIT` - shutdown service
- `SIGUSR1` - reopen file descriptors for log (logrotate)


## User behavior

The component os_signals::ProcessorComponent stores os_signals::Processor
and listens to `SIGUSR1` and `SIGUSR2` signals.
You can use `AddListener` function to subscribe to these signals.

For example, we use signal `SIGUSR1` in components::Logging for reopening files
after executing [logrotate](https://github.com/logrotate/logrotate).


### Example

In the component constructor, pass `context.Scopes()` to @ref os_signals::Processor::AddListener.
The component's scopes register the listener after construction and unsubscribe it before destruction.
For example, components::Logging registers its log rotation handler here:

@snippet core/src/logging/component.cpp  Signals sample - init


----------

@htmlonly <div class="bottom-nav"> @endhtmlonly
⇦ @ref scripts/docs/en/userver/dns_control.md | @ref scripts/docs/en/userver/deadline_propagation.md ⇨
@htmlonly </div> @endhtmlonly
